from __future__ import annotations

from contextlib import asynccontextmanager
from typing import Literal
from fastapi import FastAPI, HTTPException
from fastapi.exceptions import RequestValidationError
from fastapi.responses import JSONResponse
from starlette.exceptions import HTTPException as StarletteHTTPException
from . import __version__
from .models import warmup_models
from .pipeline import (
    LayoutTokenExpiredError,
    layout_cache,
    analyze_and_restore_page,
    detect_page_layout,
    restore_page_from_layout,
    typeset_and_render_page,
)
from .preprocess import detect_seam_split_need
from .ocr_tps import get_ocr_runtime_status
from .codec import InvalidImageError, decode_image_b64
from .schemas import (
    AnalyzeOperationRequest,
    AnalyzeResponse,
    DetectLayoutResponse,
    RenderRequest,
    RenderResponse,
    RestoreRequest,
)
from pydantic import BaseModel


@asynccontextmanager
async def _lifespan(_app: FastAPI):
    warmup_models(blocking=False)
    yield


app = FastAPI(title="Prism-T Engine", version=__version__, lifespan=_lifespan, openapi_url=None)


def error_response(status: int, code: str, message: str, headers=None, detail=None) -> JSONResponse:
    return JSONResponse({"code": code, "error": message, "detail": message if detail is None else detail},
                        status_code=status, headers=headers)


@app.exception_handler(StarletteHTTPException)
async def http_error(_request, exc: StarletteHTTPException):
    codes = {404: "not_found", 405: "method_not_allowed", 410: "layout_expired", 422: "invalid_request"}
    return error_response(exc.status_code, codes.get(exc.status_code, "engine_error"), str(exc.detail), exc.headers)


@app.exception_handler(RequestValidationError)
async def validation_error(_request, exc: RequestValidationError):
    detail = [{key: item[key] for key in ("loc", "type", "msg")} for item in exc.errors()]
    reasons = [".".join(map(str, item["loc"])) + ": " + item["msg"] for item in detail[:4]]
    return error_response(422, "invalid_request", "; ".join(reasons) or "invalid request", detail=detail)


@app.exception_handler(InvalidImageError)
async def image_error(_request, exc: InvalidImageError):
    return error_response(422, "invalid_request", str(exc))


@app.exception_handler(Exception)
async def internal_error(_request, _exc: Exception):
    return error_response(500, "engine_error", "compute engine operation failed; see the engine log")


class SeamCheckRequest(BaseModel):
    top_png_b64: str
    bottom_png_b64: str


class SeamCheckResponse(BaseModel):
    needs_stitch: bool


@app.get("/health")
def health() -> dict:
    from .models import hardware_status, status
    from .source_ocr import source_ocr_directory
    ocr_status = get_ocr_runtime_status()
    return {
        "status": "ok",
        "version": __version__,
        "layout_cache": layout_cache.stats(),
        "device": ocr_status["requested_device"],
        "hardware": hardware_status(),
        "ocr": ocr_status,
        "source_ocr": {"path": str(source_ocr_directory()), "available": (source_ocr_directory() / "onnx/mangaocr_nar_small_fp32.onnx").is_file()},
        "models": status(),
    }


@app.post("/v1/analyze", response_model=AnalyzeResponse | DetectLayoutResponse)
def analyze_endpoint(
    req: AnalyzeOperationRequest, stage: Literal["full", "layout", "restore"] = "full"
) -> AnalyzeResponse | DetectLayoutResponse:
    if stage == "restore":
        try:
            return restore_page_from_layout(RestoreRequest.model_validate(req.model_dump(exclude_unset=True)))
        except LayoutTokenExpiredError as exc:
            raise HTTPException(status_code=410, detail=str(exc)) from exc
    if not req.image_png_b64:
        raise HTTPException(status_code=422, detail="image_png_b64 is required")
    if stage == "layout":
        return detect_page_layout(req)
    return analyze_and_restore_page(req)


@app.post("/v1/render", response_model=RenderResponse)
def render_endpoint(req: RenderRequest) -> RenderResponse:
    return typeset_and_render_page(req)


@app.post("/v1/check_seam", response_model=SeamCheckResponse)
def check_seam_endpoint(req: SeamCheckRequest) -> SeamCheckResponse:
    top_rgb = decode_image_b64(req.top_png_b64, mode="RGB")
    bot_rgb = decode_image_b64(req.bottom_png_b64, mode="RGB")
    return SeamCheckResponse(needs_stitch=detect_seam_split_need(top_rgb, bot_rgb))
