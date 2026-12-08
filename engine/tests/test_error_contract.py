from fastapi.testclient import TestClient

from prism_t_engine.app import app


def test_engine_error_contract():
    client = TestClient(app, raise_server_exceptions=False)
    for method, path, payload, status, code in [
        ("GET", "/missing", None, 404, "not_found"),
        ("GET", "/v1/render", None, 405, "method_not_allowed"),
        ("POST", "/v1/render", {"dom": "private-input"}, 422, "invalid_request"),
        ("POST", "/v1/check_seam", {"top_png_b64": "private-input", "bottom_png_b64": ""}, 422, "invalid_request"),
        ("POST", "/v1/analyze?stage=restore", {"layout_token": "expired"}, 410, "layout_expired"),
    ]:
        response = client.request(method, path, json=payload)
        assert response.status_code == status
        assert response.json()["code"] == code
        assert response.json()["error"]
        assert "private-input" not in response.text


def test_unexpected_operator_failure_hides_exception_details(monkeypatch):
    def fail(_request):
        raise RuntimeError("private model path and traceback")

    monkeypatch.setattr("prism_t_engine.app.typeset_and_render_page", fail)
    client = TestClient(app, raise_server_exceptions=False)
    response = client.post("/v1/render", json={"dom": {"width": 1, "height": 1}, "raw_image_png_b64": ""})
    assert response.status_code == 500
    assert response.json()["code"] == "engine_error"
    assert "private model path" not in response.text
