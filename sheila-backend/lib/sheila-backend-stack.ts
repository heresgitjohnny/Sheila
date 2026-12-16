import * as path from 'path';
import { readFileSync } from 'fs';
import { CfnOutput, Duration, RemovalPolicy, Stack, StackProps } from 'aws-cdk-lib';
import * as agentcore from 'aws-cdk-lib/aws-bedrockagentcore';
import * as cognito from 'aws-cdk-lib/aws-cognito';
import * as dynamodb from 'aws-cdk-lib/aws-dynamodb';
import * as ecrAssets from 'aws-cdk-lib/aws-ecr-assets';
import * as iam from 'aws-cdk-lib/aws-iam';
import * as kms from 'aws-cdk-lib/aws-kms';
import * as lambda from 'aws-cdk-lib/aws-lambda';
import * as logs from 'aws-cdk-lib/aws-logs';
import * as s3 from 'aws-cdk-lib/aws-s3';
import * as s3deploy from 'aws-cdk-lib/aws-s3-deployment';
import * as s3n from 'aws-cdk-lib/aws-s3-notifications';
import { Construct } from 'constructs';

export interface SheilaBackendProps extends StackProps {
  /** false removes every model whose routing is "Global" from the menu and from IAM. */
  allowGlobalModels: boolean;
  /** How long a paired device can go before a full password + code + voice sign-in. */
  fullSignInDays: number;
  /** Minimum cosine similarity for a voice match. */
  voiceThreshold: number;
  pollyVoice: string;
}

interface Model {
  key: string;
  vendor: string;
  name: string;
  modelId: string;
  routing: 'AU' | 'Global';
  logo?: string;
  requestFields?: Record<string, unknown>;
}

const ROOT = path.join(__dirname, '..');
const SERVICES = path.join(ROOT, 'services');
const PROFILE_PREFIX = /^(global|au|apac)\./;

export class SheilaBackendStack extends Stack {
  constructor(scope: Construct, id: string, props: SheilaBackendProps) {
    super(scope, id, props);
    this.validate(props);
    const models = this.loadModels(props.allowGlobalModels);

    // ---------------------------------------------------------------- storage
    const key = new kms.Key(this, 'VoiceprintKey', {
      description: 'Encrypts Sheila voiceprints and sign-in challenges',
      enableKeyRotation: true,
      removalPolicy: RemovalPolicy.RETAIN,
    });
    const table = new dynamodb.Table(this, 'Table', {
      partitionKey: { name: 'pk', type: dynamodb.AttributeType.STRING },
      billingMode: dynamodb.BillingMode.PAY_PER_REQUEST,
      encryption: dynamodb.TableEncryption.CUSTOMER_MANAGED,
      encryptionKey: key,
      timeToLiveAttribute: 'ttl',
      deletionProtection: true,
      removalPolicy: RemovalPolicy.RETAIN,
    });
    const bucketDefaults: s3.BucketProps = {
      blockPublicAccess: s3.BlockPublicAccess.BLOCK_ALL,
      encryption: s3.BucketEncryption.S3_MANAGED,
      enforceSSL: true,
      objectOwnership: s3.ObjectOwnership.BUCKET_OWNER_ENFORCED,
      removalPolicy: RemovalPolicy.DESTROY,
      autoDeleteObjects: true,
    };
    // Clips are deleted as soon as they are scored. The lifecycle rule is the safety net.
    const clips = new s3.Bucket(this, 'VoiceClips', {
      ...bucketDefaults,
      lifecycleRules: [{ expiration: Duration.days(1) }],
    });
    const config = new s3.Bucket(this, 'ModelConfig', bucketDefaults);
    const configDeployment = new s3deploy.BucketDeployment(this, 'DeployModelConfig', {
      destinationBucket: config,
      sources: [
        s3deploy.Source.jsonData('models.json', models),
        s3deploy.Source.asset(path.join(ROOT, 'config'), { exclude: ['models.json'] }),
      ],
    });

    // ---------------------------------------------------------- speaker check
    const speakerCheck = new lambda.DockerImageFunction(this, 'SpeakerCheck', {
      description: 'Checks spoken digits and matches the voice to the stored voiceprint',
      code: lambda.DockerImageCode.fromImageAsset(SERVICES, {
        file: 'speaker/Dockerfile',
        platform: ecrAssets.Platform.LINUX_ARM64,
        exclude: ['agent', 'auth', '**/__pycache__'],
      }),
      architecture: lambda.Architecture.ARM_64,
      memorySize: 2048,
      timeout: Duration.seconds(60),
      retryAttempts: 0,
      environment: {
        TABLE: table.tableName,
        VOICE_THRESHOLD: String(props.voiceThreshold),
      },
      logGroup: this.logGroup('SpeakerCheckLogs'),
    });
    table.grantReadWriteData(speakerCheck);
    clips.grantRead(speakerCheck, 'challenges/*');
    clips.grantDelete(speakerCheck, 'challenges/*');
    speakerCheck.addToRolePolicy(new iam.PolicyStatement({
      actions: ['transcribe:StartStreamTranscription'],
      resources: ['*'], // This action has no resource-level permissions.
    }));
    clips.addEventNotification(
      s3.EventType.OBJECT_CREATED, new s3n.LambdaDestination(speakerCheck), { prefix: 'challenges/' });

    // ---------------------------------------------------------------- sign-in
    const authCode = lambda.Code.fromAsset(SERVICES, {
      exclude: ['agent', 'speaker', '**/__pycache__'],
    });
    const trigger = (name: string, handler: string) => {
      const fn = new lambda.Function(this, name, {
        runtime: lambda.Runtime.PYTHON_3_13,
        architecture: lambda.Architecture.ARM_64,
        code: authCode,
        handler: `auth.handlers.${handler}`,
        memorySize: 512,
        timeout: Duration.seconds(5), // Cognito gives up on a trigger after 5 seconds.
        environment: {
          TABLE: table.tableName,
          CLIPS_BUCKET: clips.bucketName,
          SPEAKER_FUNCTION: speakerCheck.functionName,
        },
        logGroup: this.logGroup(`${name}Logs`),
      });
      return fn;
    };
    const define = trigger('DefineAuth', 'define');
    const create = trigger('CreateAuth', 'create');
    const verify = trigger('VerifyAuth', 'verify');
    table.grantReadData(define);
    table.grantReadWriteData(create);
    table.grantReadWriteData(verify);
    clips.grantPut(create, 'challenges/*'); // Signs the device's one-off upload link.
    speakerCheck.grantInvoke(create); // Warms the model while the user reads the digits.

    const pool = new cognito.UserPool(this, 'Users', {
      selfSignUpEnabled: false,
      signInAliases: { username: true },
      signInCaseSensitive: false,
      standardAttributes: { email: { required: true, mutable: true } },
      mfa: cognito.Mfa.REQUIRED,
      mfaSecondFactor: { otp: true, sms: false },
      passwordPolicy: {
        minLength: 14, requireDigits: true, requireLowercase: true,
        requireUppercase: false, requireSymbols: false, // Easier on a 3.49" keyboard.
        tempPasswordValidity: Duration.days(1),
      },
      accountRecovery: cognito.AccountRecovery.NONE, // An admin resets passwords.
      lambdaTriggers: {
        defineAuthChallenge: define,
        createAuthChallenge: create,
        verifyAuthChallengeResponse: verify,
      },
      deletionProtection: true,
      removalPolicy: RemovalPolicy.RETAIN,
    });

    // The device can only sign in through the custom flow, so it can't skip the voice step.
    const deviceClient = pool.addClient('Device', {
      authFlows: { custom: true },
      disableOAuth: true,
      generateSecret: false,
      preventUserExistenceErrors: true,
      enableTokenRevocation: true,
      authSessionValidity: Duration.minutes(10),
      accessTokenValidity: Duration.hours(1),
      idTokenValidity: Duration.hours(1),
      refreshTokenValidity: Duration.days(props.fullSignInDays),
    });
    // Used by tools/users.py with admin credentials to register the authenticator app.
    // The Sheila service does not accept this client's tokens.
    const enrolmentClient = pool.addClient('Enrolment', {
      authFlows: { adminUserPassword: true },
      disableOAuth: true,
      generateSecret: false,
      accessTokenValidity: Duration.minutes(5),
      idTokenValidity: Duration.minutes(5),
      refreshTokenValidity: Duration.hours(1),
    });

    // --------------------------------------------------------- Sheila service
    const image = new ecrAssets.DockerImageAsset(this, 'ServiceImage', {
      directory: SERVICES,
      file: 'agent/Dockerfile',
      platform: ecrAssets.Platform.LINUX_ARM64,
      exclude: ['speaker', 'auth', '**/__pycache__'],
    });
    const role = this.serviceRole(models, image);
    table.grantReadWriteData(role);
    clips.grantPut(role, 'challenges/*');
    config.grantRead(role);

    const runtime = new agentcore.CfnRuntime(this, 'Service', {
      agentRuntimeName: 'sheila',
      description: 'Sheila voice conversation service',
      agentRuntimeArtifact: { containerConfiguration: { containerUri: image.imageUri } },
      roleArn: role.roleArn,
      networkConfiguration: { networkMode: 'PUBLIC' },
      protocolConfiguration: 'HTTP',
      authorizerConfiguration: {
        customJwtAuthorizer: {
          discoveryUrl:
            `https://cognito-idp.${this.region}.amazonaws.com/${pool.userPoolId}/.well-known/openid-configuration`,
          allowedClients: [deviceClient.userPoolClientId],
        },
      },
      requestHeaderConfiguration: { requestHeaderAllowlist: ['Authorization'] },
      lifecycleConfiguration: { idleRuntimeSessionTimeout: 300, maxLifetime: 3600 },
      environmentVariables: {
        SHEILA_REGION: this.region,
        TABLE: table.tableName,
        CLIPS_BUCKET: clips.bucketName,
        CONFIG_BUCKET: config.bucketName,
        DEVICE_CLIENT_ID: deviceClient.userPoolClientId,
        POLLY_VOICE: props.pollyVoice,
      },
    });
    // AgentCore checks image access on creation, so the role's policy must exist first.
    runtime.node.addDependency(role, configDeployment);

    // ---------------------------------------------------------------- outputs
    const encodedArn =
      `arn%3A${this.partition}%3Abedrock-agentcore%3A${this.region}%3A${this.account}` +
      `%3Aruntime%2F${runtime.attrAgentRuntimeId}`;
    const outputs: Record<string, string> = {
      Region: this.region,
      UserPoolId: pool.userPoolId,
      DeviceClientId: deviceClient.userPoolClientId,
      EnrolmentClientId: enrolmentClient.userPoolClientId,
      TableName: table.tableName,
      SpeakerCheckLogGroup: speakerCheck.logGroup.logGroupName,
      WebSocketUrl:
        `wss://bedrock-agentcore.${this.region}.amazonaws.com/runtimes/${encodedArn}/ws?qualifier=DEFAULT`,
    };
    for (const [name, value] of Object.entries(outputs)) new CfnOutput(this, name, { value });
  }

  private validate(props: SheilaBackendProps) {
    if (!(props.fullSignInDays >= 1 && props.fullSignInDays <= 365)) {
      throw new Error('fullSignInDays must be between 1 and 365');
    }
    if (!(props.voiceThreshold > 0 && props.voiceThreshold < 1)) {
      throw new Error('voiceThreshold must be between 0 and 1');
    }
  }

  private loadModels(allowGlobal: boolean): Model[] {
    const all: Model[] = JSON.parse(readFileSync(path.join(ROOT, 'config/models.json'), 'utf8'));
    for (const m of all) {
      if (m.modelId.startsWith('global.') && m.routing !== 'Global') {
        throw new Error(`${m.key}: a global.* model must have routing "Global"`);
      }
    }
    if (new Set(all.map((m) => m.key)).size !== all.length) throw new Error('Model keys must be unique');
    const models = all.filter((m) => allowGlobal || m.routing === 'AU');
    if (models.length === 0) throw new Error('config/models.json leaves no models to offer');
    return models;
  }

  private logGroup(name: string) {
    return new logs.LogGroup(this, name, {
      retention: logs.RetentionDays.ONE_MONTH,
      removalPolicy: RemovalPolicy.DESTROY,
    });
  }

  private serviceRole(models: Model[], image: ecrAssets.DockerImageAsset) {
    const role = new iam.Role(this, 'ServiceRole', {
      assumedBy: new iam.ServicePrincipal('bedrock-agentcore.amazonaws.com', {
        conditions: {
          StringEquals: { 'aws:SourceAccount': this.account },
          ArnLike: { 'aws:SourceArn': `arn:${this.partition}:bedrock-agentcore:${this.region}:${this.account}:*` },
        },
      }),
    });
    image.repository.grantPull(role);

    // Only the models on the menu can be called.
    const modelArns = new Set<string>();
    for (const m of models) {
      // The region is a wildcard because cross-region profiles choose the destination.
      modelArns.add(`arn:${this.partition}:bedrock:*::foundation-model/${m.modelId.replace(PROFILE_PREFIX, '')}`);
      if (PROFILE_PREFIX.test(m.modelId)) {
        modelArns.add(`arn:${this.partition}:bedrock:${this.region}:${this.account}:inference-profile/${m.modelId}`);
      }
      if (m.modelId.includes('openai.')) {
        // OpenAI models also need access to the account's default Bedrock project.
        modelArns.add(`arn:${this.partition}:bedrock:${this.region}:${this.account}:project/default`);
      }
    }
    role.addToPolicy(new iam.PolicyStatement({
      actions: ['bedrock:InvokeModel', 'bedrock:InvokeModelWithResponseStream'],
      resources: [...modelArns],
    }));
    role.addToPolicy(new iam.PolicyStatement({
      actions: ['transcribe:StartStreamTranscription', 'polly:SynthesizeSpeech'],
      resources: ['*'],
    }));
    const logArn = `arn:${this.partition}:logs:${this.region}:${this.account}:log-group`;
    role.addToPolicy(new iam.PolicyStatement({
      actions: ['logs:CreateLogGroup', 'logs:DescribeLogStreams', 'logs:CreateLogStream', 'logs:PutLogEvents'],
      resources: [
        `${logArn}:/aws/bedrock-agentcore/runtimes/*`,
        `${logArn}:/aws/bedrock-agentcore/runtimes/*:log-stream:*`,
      ],
    }));
    role.addToPolicy(new iam.PolicyStatement({
      actions: ['logs:DescribeLogGroups'], resources: [`${logArn}:*`],
    }));
    return role;
  }
}
