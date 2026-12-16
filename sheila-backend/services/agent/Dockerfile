FROM public.ecr.aws/docker/library/python:3.12-slim
WORKDIR /app
COPY agent/requirements.txt .
RUN pip install --no-cache-dir --only-binary=:all: -r requirements.txt
COPY shared shared
COPY agent agent
RUN useradd --no-create-home sheila
USER sheila
EXPOSE 8080
CMD ["uvicorn", "agent.server:app", "--host", "0.0.0.0", "--port", "8080", "--ws-max-size", "65536", "--no-access-log"]
