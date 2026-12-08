// Package engineassets exposes the model manifest shipped with the Python engine.
package engineassets

import (
	_ "embed"
	"encoding/json"
)

//go:embed prism_t_engine/model_assets.json
var manifest []byte

type Model struct {
	Name     string
	Label    string
	Filename string
	URL      string
	SHA256   string
}

func Models() []Model {
	var models []Model
	if err := json.Unmarshal(manifest, &models); err != nil {
		panic("invalid embedded model manifest: " + err.Error())
	}
	return models
}
