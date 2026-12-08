package source

import (
	"encoding/json"
	"fmt"
	"slices"
	"strings"
)

// Reading order in a IIIF book is the sequence of canvases. Thumbnails,
// annotations and OCR attachments are not pages.
type iiifImage struct {
	ID         string `json:"id"`
	LegacyID   string `json:"@id"`
	Type       string `json:"type"`
	LegacyType string `json:"@type"`
	Format     string `json:"format"`
}

func parseIIIFManifest(base string, data []byte) (BrowseResult, bool, error) {
	var header struct {
		Type       string `json:"type"`
		LegacyType string `json:"@type"`
	}
	if json.Unmarshal(data, &header) != nil || (header.Type != "Manifest" && header.LegacyType != "sc:Manifest") {
		return BrowseResult{}, false, nil
	}
	var manifest struct {
		Label     json.RawMessage `json:"label"`
		Sequences []struct {
			Canvases []struct {
				Images []struct {
					Resource iiifImage `json:"resource"`
				} `json:"images"`
			} `json:"canvases"`
		} `json:"sequences"`
		Items []struct {
			Items []struct {
				Items []struct {
					Motivation string          `json:"motivation"`
					Body       json.RawMessage `json:"body"`
				} `json:"items"`
			} `json:"items"`
		} `json:"items"`
	}
	if err := json.Unmarshal(data, &manifest); err != nil {
		return BrowseResult{}, true, fmt.Errorf("invalid IIIF manifest: %w", err)
	}
	title := iiifTitle(manifest.Label)
	result := BrowseResult{Kind: "pages", SourceKind: "iiif", Title: title, WorkTitle: title}
	addCanvas := func(index int, images []iiifImage) error {
		if len(images) != 1 {
			return fmt.Errorf("IIIF canvas %d needs a single full-page painting image; found %d", index+1, len(images))
		}
		image := images[0]
		kind := firstNonEmpty(image.Type, image.LegacyType)
		page := resolveRef(base, firstNonEmpty(image.ID, image.LegacyID))
		if _, err := ValidateHTTPURL(page); err != nil || (kind != "" && kind != "Image" && kind != "dctypes:Image") || (image.Format != "" && !isPageMediaType(image.Format)) {
			return fmt.Errorf("IIIF canvas %d has no supported full-page image", index+1)
		}
		result.Pages = append(result.Pages, PageAsset{Index: index, Filename: filenameFromURL(page, index), URL: page})
		return nil
	}
	if header.LegacyType == "sc:Manifest" && len(manifest.Sequences) > 0 {
		for i, canvas := range manifest.Sequences[0].Canvases {
			var images []iiifImage
			for _, painting := range canvas.Images {
				images = append(images, painting.Resource)
			}
			if err := addCanvas(i, images); err != nil {
				return BrowseResult{}, true, err
			}
		}
	} else {
		for i, canvas := range manifest.Items {
			var images []iiifImage
			for _, page := range canvas.Items {
				for _, annotation := range page.Items {
					if annotation.Motivation != "painting" {
						continue
					}
					var image iiifImage
					if json.Unmarshal(annotation.Body, &image) != nil {
						return BrowseResult{}, true, fmt.Errorf("unsupported painting body on IIIF canvas %d", i+1)
					}
					images = append(images, image)
				}
			}
			if err := addCanvas(i, images); err != nil {
				return BrowseResult{}, true, err
			}
		}
	}
	if len(result.Pages) == 0 {
		return BrowseResult{}, true, fmt.Errorf("IIIF manifest contains no image canvases")
	}
	return result, true, nil
}

func iiifTitle(label json.RawMessage) string {
	var plain string
	if json.Unmarshal(label, &plain) == nil && strings.TrimSpace(plain) != "" {
		return plain
	}
	var labels map[string][]string
	if json.Unmarshal(label, &labels) == nil {
		keys := make([]string, 0, len(labels))
		for k := range labels {
			keys = append(keys, k)
		}
		slices.Sort(keys)
		for _, key := range append([]string{"zh", "ja", "en", "none"}, keys...) {
			if text := strings.TrimSpace(strings.Join(labels[key], " ")); text != "" {
				return text
			}
		}
	}
	return "IIIF manifest"
}
