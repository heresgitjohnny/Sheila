FROM public.ecr.aws/lambda/python:3.12

# WeSpeaker ResNet34 speaker model, trained on VoxCeleb. The checksum pins the exact file.
ADD --checksum=sha256:ce2c5db3fb2c438f1d58de35577c951bc27ea0d41ef74968de4a480a1a59e39b --chmod=644 \
    https://github.com/k2-fsa/sherpa-onnx/releases/download/speaker-recongition-models/wespeaker_en_voxceleb_resnet34_LM.onnx \
    /opt/model.onnx

COPY speaker/requirements.txt .
RUN pip install --no-cache-dir --only-binary=:all: -r requirements.txt

COPY shared ${LAMBDA_TASK_ROOT}/shared
COPY speaker ${LAMBDA_TASK_ROOT}/speaker
CMD ["speaker.handler.handler"]
