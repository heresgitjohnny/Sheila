"""AgentCore Runtime container: GET /ping for health and a WebSocket on /ws."""
import logging
import os

from starlette.applications import Starlette
from starlette.responses import JSONResponse
from starlette.routing import Route, WebSocketRoute

from agent.session import Session

# Unlike Lambda, this container has to tell boto3 which region to use.
if region := os.environ.get("SHEILA_REGION"):
    os.environ["AWS_REGION"] = os.environ["AWS_DEFAULT_REGION"] = region

logging.basicConfig(level=logging.INFO, format="%(levelname)s %(name)s %(message)s")


async def ping(_request):
    return JSONResponse({"status": "Healthy"})


async def invocations(_request):
    return JSONResponse({"error": "Connect to /ws instead"}, status_code=400)


async def voice(websocket):
    await websocket.accept()
    await Session(websocket).run()


app = Starlette(routes=[
    Route("/ping", ping),
    Route("/invocations", invocations, methods=["POST"]),
    WebSocketRoute("/ws", voice),
])
