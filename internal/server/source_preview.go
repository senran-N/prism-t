package server

import (
	"encoding/json"
	"net/http"

	"prism-t/internal/source"
)

func (s *Server) handleSourcePreview(w http.ResponseWriter, r *http.Request) {
	var req struct {
		SourceID int64            `json:"source_id"`
		Page     source.PageAsset `json:"page"`
	}
	if err := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20)).Decode(&req); err != nil {
		writeErr(w, 400, "invalid source preview request")
		return
	}
	cl, _, err := s.sourceSession(r.Context(), req.SourceID, nil, req.Page.URL)
	if err != nil {
		writeFailure(w, 500, err)
		return
	}
	load := cl.PreviewPage
	if r.URL.Path == "/api/v1/sources/read" {
		load = cl.ReadPage
	}
	thumbnail, err := load(r.Context(), req.Page)
	if err != nil {
		writeFailure(w, 502, err)
		return
	}
	w.Header().Set("Cache-Control", "private, no-store")
	w.Header().Set("Content-Type", "image/png")
	_, _ = w.Write(thumbnail)
}
