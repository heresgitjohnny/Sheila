# Sheila backend

AWS backend for a voice assistant on the Waveshare ESP32-S3-Touch-LCD-3.49.

- [DEPLOYMENT.md](DEPLOYMENT.md): deploy it, add users, test it
- [PROTOCOL.md](PROTOCOL.md): what the device firmware sends and receives

| Folder | Contents |
|---|---|
| `lib`, `bin` | CDK stack |
| `config` | Model menu and logos |
| `services/auth` | Cognito sign-in triggers |
| `services/speaker` | Speaker check |
| `services/agent` | Sheila's conversation service |
| `services/shared` | Code that the services share |
| `tools` | User admin, model check and laptop client |
| `tests` | Automated tests |

The speaker model is WeSpeaker's ResNet34, trained on VoxCeleb and downloaded from the sherpa-onnx project during the build.
