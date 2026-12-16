import { App, Tags } from 'aws-cdk-lib';
import { SheilaBackendStack } from '../lib/sheila-backend-stack';

const app = new App();
const ctx = (key: string) => app.node.tryGetContext(key);
// "-c key=false" on the command line arrives as a string.
const flag = (key: string) => String(ctx(key)) === 'true';

const stack = new SheilaBackendStack(app, 'SheilaBackend', {
  env: { account: process.env.CDK_DEFAULT_ACCOUNT, region: ctx('region') },
  description: 'Sheila voice assistant backend',
  terminationProtection: true,
  allowGlobalModels: flag('allowGlobalModels'),
  fullSignInDays: Number(ctx('fullSignInDays')),
  voiceThreshold: Number(ctx('voiceThreshold')),
  pollyVoice: ctx('pollyVoice'),
});
Tags.of(stack).add('app', 'sheila');
