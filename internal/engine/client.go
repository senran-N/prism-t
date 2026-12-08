package engine

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"image/png"
	"io"
	"net/http"
	"strings"
	"sync/atomic"
	"time"

	"prism-t/internal/apperr"
	"prism-t/internal/dom"
)

// ErrEndpointNotFound indicates the operator server does not implement a newer
// endpoint (e.g., /v1/detect_layout on legacy mock servers).
var ErrEndpointNotFound = errors.New("engine endpoint not found")

type httpStatusError struct {
	StatusCode int
	problem    *apperr.Error
}

func (e *httpStatusError) Error() string { return e.problem.Message }
func (e *httpStatusError) Unwrap() error { return e.problem }

func engineResponseError(resp *http.Response) error {
	status := resp.StatusCode
	publicStatus := http.StatusBadGateway
	if status >= 400 && status < 500 {
		publicStatus = status
	} else if status == http.StatusServiceUnavailable {
		publicStatus = status
	}
	message := fmt.Sprintf("compute engine returned HTTP %d", status)
	code := ""
	var wire struct {
		Code    string          `json:"code"`
		Message string          `json:"error"`
		Detail  json.RawMessage `json:"detail"`
	}
	if json.NewDecoder(io.LimitReader(resp.Body, 8192)).Decode(&wire) == nil {
		if wire.Message != "" {
			message = wire.Message
			code = wire.Code
		} else if status < 500 {
			// Pre-contract engines returned a string detail or a Pydantic error list containing request inputs.
			_ = json.Unmarshal(wire.Detail, &message)
		}
	}
	if code == "internal_error" || (code == "" && publicStatus == http.StatusBadGateway) {
		code = "engine_error"
	}
	return &httpStatusError{StatusCode: status, problem: apperr.New(publicStatus, code, message)}
}

func engineTransportError(err error) error {
	if errors.Is(err, context.Canceled) || errors.Is(err, context.DeadlineExceeded) {
		return err
	}
	return apperr.Wrap(http.StatusServiceUnavailable, "engine_unavailable", "compute engine is unavailable; check its setup and health", err)
}

// IsEndpointNotFound reports whether err indicates an unimplemented endpoint
// (HTTP 404/405/501 or empty 200 stub response).
func IsEndpointNotFound(err error) bool {
	if errors.Is(err, ErrEndpointNotFound) {
		return true
	}
	var se *httpStatusError
	if errors.As(err, &se) {
		return se.StatusCode == http.StatusNotFound ||
			se.StatusCode == http.StatusMethodNotAllowed ||
			se.StatusCode == http.StatusNotImplemented
	}
	return false
}

type Client struct {
	baseURL       string
	http          *http.Client
	stagedAnalyze atomic.Bool
}

type HardwareStatus struct {
	ConfiguredDevice string  `json:"configured_device"`
	ActiveDevice     string  `json:"active_device"`
	CUDAAvailable    bool    `json:"cuda_available"`
	GPUName          *string `json:"gpu_name,omitempty"`
	VRAMTotalMB      *int    `json:"vram_total_mb,omitempty"`
	CPUThreads       int     `json:"cpu_threads"`
	InferenceThreads int     `json:"inference_threads"`
}

type HealthStatus struct {
	Status        string          `json:"status"`
	Version       string          `json:"version"`
	StagedAnalyze bool            `json:"staged_analyze"`
	Device        string          `json:"device"`
	Hardware      *HardwareStatus `json:"hardware,omitempty"`
	OCR           map[string]any  `json:"ocr,omitempty"`
	Models        map[string]any  `json:"models,omitempty"`
}

type AnalyzeRequest struct {
	ImagePNGB64            string          `json:"image_png_b64"`
	ReferenceEditionPNGB64 string          `json:"reference_edition_png_b64,omitempty"`
	FormatProfile          string          `json:"format_profile"`
	RecognizeText          bool            `json:"recognize_text"`
	SkipSourceOCR          bool            `json:"skip_source_ocr,omitempty"`
	SeamSlices             []dom.SeamSlice `json:"seam_slices,omitempty"`
	IsSpread               bool            `json:"is_spread"`
	GutterX                *int            `json:"gutter_x,omitempty"`
}

type AnalyzeResponse struct {
	DOM                dom.PageDOM `json:"dom"`
	CleanPreviewPNGB64 string      `json:"clean_preview_png_b64"`
}

type DetectLayoutResponse struct {
	DOM         dom.PageDOM `json:"dom"`
	LayoutToken string      `json:"layout_token"`
}

type RestoreRequest struct {
	LayoutToken            string          `json:"layout_token"`
	ImagePNGB64            string          `json:"image_png_b64"`
	ReferenceEditionPNGB64 string          `json:"reference_edition_png_b64,omitempty"`
	FormatProfile          string          `json:"format_profile"`
	RecognizeText          bool            `json:"recognize_text"`
	SeamSlices             []dom.SeamSlice `json:"seam_slices,omitempty"`
	IsSpread               bool            `json:"is_spread"`
	GutterX                *int            `json:"gutter_x,omitempty"`
	ExcludeNodeIDs         []string        `json:"exclude_node_ids,omitempty"`
}

type RenderRequest struct {
	RawImagePNGB64 string      `json:"raw_image_png_b64"`
	DOM            dom.PageDOM `json:"dom"`
	TargetLang     string      `json:"target_lang"`
}

type RenderResponse struct {
	DOM             dom.PageDOM `json:"dom"`
	CompositePNGB64 string      `json:"composite_png_b64"`
	SlicePNGsB64    []string    `json:"slice_pngs_b64"`
}

func NewClient(baseURL string) *Client {
	return &Client{
		baseURL: strings.TrimRight(baseURL, "/"),
		http: &http.Client{
			Timeout: 15 * time.Minute,
		},
	}
}

func (c *Client) Health(ctx context.Context) (HealthStatus, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, c.baseURL+"/health", nil)
	if err != nil {
		return HealthStatus{}, err
	}
	resp, err := c.http.Do(req)
	if err != nil {
		return HealthStatus{}, engineTransportError(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return HealthStatus{}, engineResponseError(resp)
	}
	var hs HealthStatus
	if err := json.NewDecoder(resp.Body).Decode(&hs); err != nil {
		return HealthStatus{}, apperr.Wrap(http.StatusBadGateway, "engine_error", "compute engine returned invalid health JSON", err)
	}
	c.stagedAnalyze.Store(hs.StagedAnalyze)
	return hs, nil
}

func buildAnalyzeRequest(rawPNG []byte, refPNG []byte, profile string, slices []dom.SeamSlice, recognizeText bool) AnalyzeRequest {
	if profile == "" {
		profile = "auto"
	}
	reqPayload := AnalyzeRequest{
		ImagePNGB64:   base64.StdEncoding.EncodeToString(rawPNG),
		FormatProfile: profile,
		RecognizeText: recognizeText,
		SeamSlices:    slices,
	}
	if len(refPNG) > 0 {
		reqPayload.ReferenceEditionPNGB64 = base64.StdEncoding.EncodeToString(refPNG)
	}
	return reqPayload
}

func (c *Client) Analyze(ctx context.Context, rawPNG []byte, refPNG []byte, profile string, slices []dom.SeamSlice, recognizeText bool) (AnalyzeResponse, error) {
	reqPayload := buildAnalyzeRequest(rawPNG, refPNG, profile, slices, recognizeText)
	var out AnalyzeResponse
	if err := c.postJSON(ctx, "/v1/analyze", reqPayload, &out); err != nil {
		return AnalyzeResponse{}, err
	}
	return out, nil
}

func (c *Client) DetectLayout(ctx context.Context, rawPNG []byte, refPNG []byte, profile string, slices []dom.SeamSlice, recognizeText bool, skipSourceOCR ...bool) (DetectLayoutResponse, error) {
	reqPayload := buildAnalyzeRequest(rawPNG, refPNG, profile, slices, recognizeText)
	if len(skipSourceOCR) > 0 && skipSourceOCR[0] && !recognizeText {
		reqPayload.SkipSourceOCR = true
	}
	var out DetectLayoutResponse
	path := "/v1/detect_layout"
	if c.stagedAnalyze.Load() {
		path = "/v1/analyze?stage=layout"
	}
	if err := c.postJSON(ctx, path, reqPayload, &out); err != nil {
		if errors.Is(err, io.EOF) || IsEndpointNotFound(err) {
			return DetectLayoutResponse{}, fmt.Errorf("%w: %v", ErrEndpointNotFound, err)
		}
		return DetectLayoutResponse{}, err
	}
	if out.LayoutToken == "" {
		return DetectLayoutResponse{}, fmt.Errorf("engine layout response did not include a layout token")
	}
	return out, nil
}

func (c *Client) RestorePage(ctx context.Context, layoutToken string, rawPNG []byte, refPNG []byte, profile string, slices []dom.SeamSlice, recognizeText bool, excludeNodeIDs []string) (AnalyzeResponse, error) {
	if profile == "" {
		profile = "auto"
	}
	imgB64 := ""
	if layoutToken == "" {
		imgB64 = base64.StdEncoding.EncodeToString(rawPNG)
	}
	reqPayload := RestoreRequest{
		LayoutToken:    layoutToken,
		ImagePNGB64:    imgB64,
		FormatProfile:  profile,
		RecognizeText:  recognizeText,
		SeamSlices:     slices,
		ExcludeNodeIDs: excludeNodeIDs,
	}
	if len(refPNG) > 0 {
		reqPayload.ReferenceEditionPNGB64 = base64.StdEncoding.EncodeToString(refPNG)
	}
	var out AnalyzeResponse
	path := "/v1/restore_page"
	if c.stagedAnalyze.Load() {
		path = "/v1/analyze?stage=restore"
	}
	if err := c.postJSON(ctx, path, reqPayload, &out); err != nil {
		var se *httpStatusError
		if errors.As(err, &se) && se.StatusCode == http.StatusGone && reqPayload.ImagePNGB64 == "" && len(rawPNG) > 0 {
			reqPayload.ImagePNGB64 = base64.StdEncoding.EncodeToString(rawPNG)
			out = AnalyzeResponse{}
			if retryErr := c.postJSON(ctx, path, reqPayload, &out); retryErr != nil {
				return AnalyzeResponse{}, retryErr
			}
			return out, nil
		}
		return AnalyzeResponse{}, err
	}
	return out, nil
}

type debugPatchLayers struct {
	SourceObservedInkPNGB64  string
	SourceDomainPNGB64       string
	RefinedStrokePNGB64      string
	InpaintUnknownPNGB64     string
	InferredBackgroundPNGB64 string
	BoundaryOpacityPNGB64    string
}

// stripDebugPatchLayers omits ledger-only diagnostic base64 blobs from the /v1/render
// HTTP payload without mutating the caller's PageDOM, returning them for re-attachment.
func stripDebugPatchLayers(pageDOM dom.PageDOM) (dom.PageDOM, map[string]debugPatchLayers) {
	if len(pageDOM.Nodes) == 0 {
		return pageDOM, nil
	}
	saved := make(map[string]debugPatchLayers, len(pageDOM.Nodes))
	strippedNodes := make([]dom.TextNode, len(pageDOM.Nodes))
	copy(strippedNodes, pageDOM.Nodes)
	for i := range strippedNodes {
		p := &strippedNodes[i].Patches
		b, roi := strippedNodes[i].BBox, p.ROI
		// When a drag expands the ROI, the renderer must pad its evidence rasters too.
		if len(b) == 4 && len(roi) == 4 &&
			(b[0] < roi[0] || b[1] < roi[1] || b[0]+b[2] > roi[0]+roi[2] || b[1]+b[3] > roi[1]+roi[3]) {
			continue
		}
		if p.SourceObservedInkPNGB64 != "" || p.SourceDomainPNGB64 != "" ||
			p.RefinedStrokePNGB64 != "" || p.InpaintUnknownPNGB64 != "" ||
			p.InferredBackgroundPNGB64 != "" || p.BoundaryOpacityPNGB64 != "" {
			saved[strippedNodes[i].ID] = debugPatchLayers{
				SourceObservedInkPNGB64:  p.SourceObservedInkPNGB64,
				SourceDomainPNGB64:       p.SourceDomainPNGB64,
				RefinedStrokePNGB64:      p.RefinedStrokePNGB64,
				InpaintUnknownPNGB64:     p.InpaintUnknownPNGB64,
				InferredBackgroundPNGB64: p.InferredBackgroundPNGB64,
				BoundaryOpacityPNGB64:    p.BoundaryOpacityPNGB64,
			}
		}
		p.SourceObservedInkPNGB64 = ""
		p.SourceDomainPNGB64 = ""
		p.RefinedStrokePNGB64 = ""
		p.InpaintUnknownPNGB64 = ""
		p.InferredBackgroundPNGB64 = ""
		p.BoundaryOpacityPNGB64 = ""
	}
	pageDOM.Nodes = strippedNodes
	return pageDOM, saved
}

func restoreDebugPatchLayers(pageDOM *dom.PageDOM, saved map[string]debugPatchLayers) {
	if pageDOM == nil || len(saved) == 0 {
		return
	}
	for i := range pageDOM.Nodes {
		orig, ok := saved[pageDOM.Nodes[i].ID]
		if !ok {
			continue
		}
		p := &pageDOM.Nodes[i].Patches
		if p.SourceObservedInkPNGB64 == "" {
			p.SourceObservedInkPNGB64 = orig.SourceObservedInkPNGB64
		}
		if p.SourceDomainPNGB64 == "" {
			p.SourceDomainPNGB64 = orig.SourceDomainPNGB64
		}
		if p.RefinedStrokePNGB64 == "" {
			p.RefinedStrokePNGB64 = orig.RefinedStrokePNGB64
		}
		if p.InpaintUnknownPNGB64 == "" {
			p.InpaintUnknownPNGB64 = orig.InpaintUnknownPNGB64
		}
		if p.InferredBackgroundPNGB64 == "" {
			p.InferredBackgroundPNGB64 = orig.InferredBackgroundPNGB64
		}
		if p.BoundaryOpacityPNGB64 == "" {
			p.BoundaryOpacityPNGB64 = orig.BoundaryOpacityPNGB64
		}
	}
}

func (c *Client) Render(ctx context.Context, rawPNG []byte, pageDOM dom.PageDOM, targetLang string) (RenderResponse, error) {
	strippedDOM, savedDebug := stripDebugPatchLayers(pageDOM)
	reqPayload := RenderRequest{
		RawImagePNGB64: base64.StdEncoding.EncodeToString(rawPNG),
		DOM:            strippedDOM,
		TargetLang:     targetLang,
	}
	var out RenderResponse
	if err := c.postJSON(ctx, "/v1/render", reqPayload, &out); err != nil {
		return RenderResponse{}, err
	}
	img, decodeErr := png.DecodeConfig(base64.NewDecoder(base64.StdEncoding, strings.NewReader(out.CompositePNGB64)))
	if decodeErr != nil {
		return RenderResponse{}, apperr.Wrap(http.StatusBadGateway, "engine_error", "render returned an invalid composite PNG", decodeErr)
	}
	if pageDOM.Width > 0 && pageDOM.Height > 0 && (img.Width != pageDOM.Width || img.Height != pageDOM.Height) {
		return RenderResponse{}, apperr.New(http.StatusBadGateway, "engine_error", fmt.Sprintf("render returned %dx%d for a %dx%d canvas", img.Width, img.Height, pageDOM.Width, pageDOM.Height))
	}
	if out.DOM.Metrics.UnmaskedLInf != 0 {
		return RenderResponse{}, apperr.New(http.StatusBadGateway, "engine_error", fmt.Sprintf("render changed protected pixels (L_inf=%d)", out.DOM.Metrics.UnmaskedLInf))
	}
	out.DOM.TargetLang = pageDOM.TargetLang
	out.DOM.NameBindings = pageDOM.NameBindings
	restoreDebugPatchLayers(&out.DOM, savedDebug)
	return out, nil
}

func (c *Client) CheckSeam(ctx context.Context, topPNG, bottomPNG []byte) (bool, error) {
	payload := map[string]string{
		"top_png_b64":    base64.StdEncoding.EncodeToString(topPNG),
		"bottom_png_b64": base64.StdEncoding.EncodeToString(bottomPNG),
	}
	var out struct {
		NeedsStitch bool `json:"needs_stitch"`
	}
	if err := c.postJSON(ctx, "/v1/check_seam", payload, &out); err != nil {
		return false, err
	}
	return out.NeedsStitch, nil
}

func (c *Client) postJSON(ctx context.Context, path string, reqBody any, respOut any) error {
	b, err := json.Marshal(reqBody)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, c.baseURL+path, bytes.NewReader(b))
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/json")
	resp, err := c.http.Do(req)
	if err != nil {
		return engineTransportError(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode >= 300 {
		return engineResponseError(resp)
	}
	if err := json.NewDecoder(resp.Body).Decode(respOut); err != nil {
		return apperr.Wrap(http.StatusBadGateway, "engine_error", "compute engine returned an invalid JSON response", err)
	}
	return nil
}
