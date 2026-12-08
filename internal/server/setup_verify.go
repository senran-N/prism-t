package server

import (
	"os"
	"strings"
)

type assetCheck struct {
	info   os.FileInfo
	digest string
}

func (m *setupManager) assetReady(path string, spec ModelAssetSpec, info os.FileInfo) bool {
	if info == nil || !info.Mode().IsRegular() || info.Size() == 0 {
		return false
	}
	if spec.SHA256 == "" {
		return true
	}
	m.verifyMu.Lock()
	defer m.verifyMu.Unlock()
	if cached, ok := m.verified[path]; ok && cached.info.Size() == info.Size() && cached.info.ModTime().Equal(info.ModTime()) && os.SameFile(cached.info, info) {
		return strings.EqualFold(cached.digest, spec.SHA256)
	}
	digest, err := assetSHA(path)
	if err != nil {
		return false
	}
	after, err := os.Stat(path)
	if err != nil || !os.SameFile(info, after) || info.Size() != after.Size() || !info.ModTime().Equal(after.ModTime()) {
		return false
	}
	if m.verified == nil {
		m.verified = make(map[string]assetCheck)
	}
	m.verified[path] = assetCheck{info: after, digest: digest}
	return strings.EqualFold(digest, spec.SHA256)
}
