package server

import (
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"slices"
	"strings"
	"time"
	"unicode"

	"prism-t/internal/apperr"
	"prism-t/internal/config"
)

// Model discovery only needs the connection settings. Never persist the draft,
// follow redirects with a credential, or return the provider's raw error body.
func (s *Server) handleListModels(w http.ResponseWriter, r *http.Request) {
	cfg, err := readCandidate(s.currentConfig(), r.Body, true)
	if err != nil || cfg.LLMBaseURL == "" {
		writeErr(w, http.StatusBadRequest, "Check the Base URL, proxy and preset.")
		return
	}
	endpoint := strings.TrimSuffix(cfg.LLMBaseURL, "/chat/completions")
	req, err := http.NewRequestWithContext(r.Context(), http.MethodGet, endpoint+"/models", nil)
	if err != nil {
		writeErr(w, http.StatusBadRequest, "Invalid model endpoint.")
		return
	}
	req.Header.Set("Accept", "application/json")
	if cfg.LLMAPIKey != "" {
		req.Header.Set("Authorization", "Bearer "+cfg.LLMAPIKey)
	}
	client := &http.Client{
		Timeout:       15 * time.Second,
		Transport:     config.NewHTTPTransport(cfg.ProxyURL),
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
	}
	defer client.CloseIdleConnections()
	resp, err := client.Do(req)
	if err != nil {
		writeErr(w, http.StatusBadGateway, "Cannot reach the provider. Check the endpoint and proxy.")
		return
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		code := "model_list_failed"
		switch resp.StatusCode {
		case http.StatusUnauthorized, http.StatusForbidden:
			code = "model_list_forbidden"
		case http.StatusNotFound, http.StatusMethodNotAllowed:
			code = "model_list_unsupported"
		}
		writeJSON(w, http.StatusBadGateway, apperr.New(http.StatusBadGateway, code, fmt.Sprintf("GET /models: HTTP %d", resp.StatusCode)))
		return
	}
	const limit = 4 << 20
	raw, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	var result struct {
		Data []struct {
			ID string `json:"id"`
		} `json:"data"`
	}
	if err != nil || len(raw) > limit || json.Unmarshal(raw, &result) != nil || result.Data == nil {
		writeErr(w, http.StatusBadGateway, "Expected an OpenAI model list (up to 4 MiB).")
		return
	}
	ids := make([]string, 0, len(result.Data))
	for _, item := range result.Data {
		id := strings.TrimSpace(item.ID)
		if id != "" && !strings.ContainsFunc(id, unicode.IsControl) && id != cfg.LLMAPIKey && id != "Bearer "+cfg.LLMAPIKey {
			ids = append(ids, id)
		}
	}
	if len(result.Data) > 0 && len(ids) == 0 {
		writeErr(w, http.StatusBadGateway, "No valid model IDs in the provider response.")
		return
	}
	slices.Sort(ids)
	w.Header().Set("Cache-Control", "no-store")
	writeJSON(w, http.StatusOK, map[string]any{"models": slices.Compact(ids)})
}
