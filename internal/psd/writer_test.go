package psd

import (
	"bytes"
	"encoding/base64"
	"encoding/binary"
	"image"
	"image/color"
	"image/png"
	"testing"

	"prism-t/internal/dom"
)

func encodeTestPNG(w, h int, c color.NRGBA) []byte {
	im := image.NewNRGBA(image.Rect(0, 0, w, h))
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			im.SetNRGBA(x, y, c)
		}
	}
	var buf bytes.Buffer
	_ = png.Encode(&buf, im)
	return buf.Bytes()
}

func TestPackBitsRoundtrip(t *testing.T) {
	cases := [][]byte{
		[]byte("A"),
		bytes.Repeat([]byte{0xFF}, 200),
		[]byte("ABCDEFGHHHHHHHHIJKLMNOOOOOOOOP"),
		make([]byte, 333),
	}
	for i := range cases[3] {
		cases[3][i] = byte((i * 37) & 0xFF)
	}
	for idx, src := range cases {
		enc := PackBitsEncode(src)
		dec, err := PackBitsDecode(enc, len(src))
		if err != nil {
			t.Fatalf("case %d decode error: %v", idx, err)
		}
		if !bytes.Equal(dec, src) {
			t.Fatalf("case %d mismatch", idx)
		}
	}
}

func TestBuildAndEncodeLayeredPSD(t *testing.T) {
	rawPNG := encodeTestPNG(64, 48, color.NRGBA{R: 245, G: 245, B: 245, A: 255})
	compPNG := encodeTestPNG(64, 48, color.NRGBA{R: 240, G: 240, B: 240, A: 255})
	patchClean := base64.StdEncoding.EncodeToString(encodeTestPNG(20, 16, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))
	patchAlpha := base64.StdEncoding.EncodeToString(encodeTestPNG(20, 16, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))
	patchZ1 := base64.StdEncoding.EncodeToString(encodeTestPNG(20, 16, color.NRGBA{R: 15, G: 15, B: 15, A: 220}))
	patchZ2 := base64.StdEncoding.EncodeToString(encodeTestPNG(20, 16, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))

	pdom := dom.PageDOM{
		SchemaVersion: 1,
		Width:         64,
		Height:        48,
		Nodes: []dom.TextNode{
			{
				ID:         "node_001",
				TargetText: "宿敌对决",
				Style:      dom.StyleSpec{BlendMode: "multiply"},
				Patches: dom.PatchLayers{
					ROI:               []int{10, 12, 20, 16},
					CleanZ0PNGB64:     patchClean,
					StrokeAlphaPNGB64: patchAlpha,
					RenderedZ1PNGB64:  patchZ1,
					Z2OccluderMaskB64: patchZ2,
				},
			},
		},
	}

	doc, err := BuildFromComicDOM(rawPNG, compPNG, pdom)
	if err != nil {
		t.Fatalf("BuildFromComicDOM: %v", err)
	}
	// Expect 4 layers: Raw, Z0 Clean, Z1 Node, Z2 Occluders
	if len(doc.Layers) != 4 {
		t.Fatalf("expected 4 PSD layers, got %d", len(doc.Layers))
	}
	if doc.Layers[2].BlendMode != "mul " {
		t.Fatalf("expected multiply blend key 'mul ', got %q", doc.Layers[2].BlendMode)
	}
	patches := &pdom.Nodes[0].Patches
	patches.Z2OccluderMaskB64 = ""
	patches.RenderedZ2ExtensionB64 = patchZ2
	withExtension, err := BuildFromComicDOM(rawPNG, compPNG, pdom)
	if err != nil {
		t.Fatalf("BuildFromComicDOM with rendered Z2 extension: %v", err)
	}
	inROI := (12*64 + 10) * 4
	if withExtension.Layers[3].RGBA[inROI+3] != 255 || withExtension.Layers[3].RGBA[3] != 0 {
		t.Fatal("render-time occluder must be exported at its ROI and kept transparent elsewhere")
	}
	if withExtension.Layers[1].RGBA[inROI+3] != 255 {
		t.Fatal("render-time occluder must not change clean-layer support")
	}

	psdBytes, err := Encode(doc)
	if err != nil {
		t.Fatalf("Encode PSD: %v", err)
	}
	if string(psdBytes[:4]) != "8BPS" {
		t.Fatalf("invalid PSD signature %q", string(psdBytes[:4]))
	}
	h := binary.BigEndian.Uint32(psdBytes[14:18])
	w := binary.BigEndian.Uint32(psdBytes[18:22])
	if w != 64 || h != 48 {
		t.Fatalf("unexpected PSD header dims %dx%d", w, h)
	}
	if !bytes.Contains(psdBytes, []byte("8BIMluni")) {
		t.Fatalf("expected Unicode luni layer name block in PSD")
	}

	// Verify ShadingMapPNGB64 modulation on diegetic_planar Z1 layer & explicit zero OpacitySet encoding
	shadePatch := base64.StdEncoding.EncodeToString(encodeTestPNG(20, 16, color.NRGBA{R: 128, G: 128, B: 128, A: 255}))
	z1Bright := base64.StdEncoding.EncodeToString(encodeTestPNG(20, 16, color.NRGBA{R: 200, G: 100, B: 50, A: 255}))
	pdomShaded := dom.PageDOM{
		SchemaVersion: 1,
		Width:         64,
		Height:        48,
		Nodes: []dom.TextNode{
			{
				ID:         "node_sign",
				FusionMode: "diegetic_planar",
				TargetText: "看板",
				Patches: dom.PatchLayers{
					ROI:              []int{4, 4, 20, 16},
					RenderedZ1PNGB64: z1Bright,
					ShadingMapPNGB64: shadePatch,
				},
			},
		},
	}
	docShaded, err := BuildFromComicDOM(rawPNG, compPNG, pdomShaded)
	if err != nil {
		t.Fatalf("BuildFromComicDOM shaded: %v", err)
	}
	z1Lyr := docShaded.Layers[2]
	// 200 * 128 / 255 ~= 100
	if z1Lyr.RGBA[0] < 98 || z1Lyr.RGBA[0] > 102 {
		t.Fatalf("expected shaded R around 100, got %d", z1Lyr.RGBA[0])
	}
	docZero := &Document{
		Width:     8,
		Height:    8,
		Composite: make([]byte, 8*8*3),
		Layers: []Layer{
			{
				Name:       "zero_op",
				Left:       0,
				Top:        0,
				Width:      8,
				Height:     8,
				RGBA:       make([]byte, 8*8*4),
				Opacity:    0,
				OpacitySet: true,
				BlendMode:  "norm",
			},
		},
	}
	if _, eErr := Encode(docZero); eErr != nil {
		t.Fatalf("Encode explicit zero opacity: %v", eErr)
	}
}

func TestBuildFromComicDOMSkipsKeepOriginalNodes(t *testing.T) {
	rawPNG := encodeTestPNG(64, 48, color.NRGBA{R: 230, G: 225, B: 220, A: 255})
	compPNG := encodeTestPNG(64, 48, color.NRGBA{R: 230, G: 225, B: 220, A: 255})
	patchClean := base64.StdEncoding.EncodeToString(encodeTestPNG(16, 12, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))
	patchAlpha := base64.StdEncoding.EncodeToString(encodeTestPNG(16, 12, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))
	patchZ1 := base64.StdEncoding.EncodeToString(encodeTestPNG(16, 12, color.NRGBA{R: 10, G: 10, B: 10, A: 240}))
	patchZ2 := base64.StdEncoding.EncodeToString(encodeTestPNG(16, 12, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))

	pdom := dom.PageDOM{
		SchemaVersion: 1,
		Width:         64,
		Height:        48,
		Nodes: []dom.TextNode{
			{
				// Excluded from restoration: empty ROI and patches must not fail PSD build.
				ID:           "node_keep_empty",
				SourceText:   "第13話",
				KeepOriginal: true,
			},
			{
				// Even if cached patches exist from an earlier pass, KeepOriginal must never erase Z0 or emit Z1/Z2.
				ID:           "node_keep_patched",
				SourceText:   "最終回",
				TargetText:   "最终回",
				KeepOriginal: true,
				Patches: dom.PatchLayers{
					ROI:               []int{2, 2, 16, 12},
					CleanZ0PNGB64:     patchClean,
					StrokeAlphaPNGB64: patchAlpha,
					RenderedZ1PNGB64:  patchZ1,
					Z2OccluderMaskB64: patchZ2,
				},
			},
			{
				ID:         "node_active",
				TargetText: "早上好",
				Patches: dom.PatchLayers{
					ROI:               []int{32, 20, 16, 12},
					CleanZ0PNGB64:     patchClean,
					StrokeAlphaPNGB64: patchAlpha,
					RenderedZ1PNGB64:  patchZ1,
				},
			},
		},
	}

	doc, err := BuildFromComicDOM(rawPNG, compPNG, pdom)
	if err != nil {
		t.Fatalf("BuildFromComicDOM with KeepOriginal nodes: %v", err)
	}
	// Expect exactly 4 layers: Raw, Z0 Clean, Z1 for node_active only, Z2 Occluders.
	if len(doc.Layers) != 4 {
		t.Fatalf("expected 4 PSD layers (no Z1 for KeepOriginal), got %d", len(doc.Layers))
	}
	if doc.Layers[2].Name != "02_Node_Z1_node_active_早上好" {
		t.Fatalf("unexpected Z1 layer name: %q", doc.Layers[2].Name)
	}
	// Pixels inside node_keep_patched ROI (2,2) must have alpha 0 on both Clean_Z0 and Z2 layers.
	keepPix := (2*64 + 2) * 4
	if doc.Layers[1].RGBA[keepPix+3] != 0 {
		t.Fatalf("KeepOriginal node wrote to 01_Restored_Clean_Z0 (alpha=%d)", doc.Layers[1].RGBA[keepPix+3])
	}
	if doc.Layers[3].RGBA[keepPix+3] != 0 {
		t.Fatalf("KeepOriginal node wrote to 99_Foreground_Occluders_Z2 (alpha=%d)", doc.Layers[3].RGBA[keepPix+3])
	}
	// Active node ROI (32,20) still gets Z0 clean plate as expected.
	activePix := (20*64 + 32) * 4
	if doc.Layers[1].RGBA[activePix+3] != 255 {
		t.Fatalf("active node missing Clean_Z0 support (alpha=%d)", doc.Layers[1].RGBA[activePix+3])
	}
	if psdBytes, err := Encode(doc); err != nil || string(psdBytes[:4]) != "8BPS" {
		t.Fatalf("Encode PSD with KeepOriginal failed: err=%v", err)
	}
}

func TestArchivedUnchangedSignKeepsOriginalInEditableLayers(t *testing.T) {
	raw := encodeTestPNG(1, 1, color.NRGBA{R: 20, G: 20, B: 20, A: 255})
	white := base64.StdEncoding.EncodeToString(encodeTestPNG(1, 1, color.NRGBA{R: 255, G: 255, B: 255, A: 255}))
	page := dom.PageDOM{Nodes: []dom.TextNode{{
		ID: "sign", BubbleKind: "diegetic_surface", SourceText: "EXIT", TargetText: "EXIT",
		Patches: dom.PatchLayers{ROI: []int{0, 0, 1, 1}, CleanZ0PNGB64: white, StrokeAlphaPNGB64: white, RenderedZ1PNGB64: white},
	}}}
	doc, err := BuildFromComicDOM(raw, raw, page)
	if err != nil {
		t.Fatal(err)
	}
	if len(doc.Layers) != 3 || doc.Layers[1].RGBA[3] != 0 || doc.Layers[2].RGBA[3] != 0 {
		t.Fatal("editable layers alter the preserved sign")
	}
}

func TestPSDStoresPageTransparency(t *testing.T) {
	raw := encodeTestPNG(2, 1, color.NRGBA{R: 101, G: 187, B: 241, A: 127})
	doc, err := BuildFromComicDOM(raw, raw, dom.PageDOM{})
	if err != nil {
		t.Fatal(err)
	}
	b, err := Encode(doc)
	if err != nil {
		t.Fatal(err)
	}
	if got := binary.BigEndian.Uint16(b[12:14]); got != 4 {
		t.Fatalf("transparent merged PSD has %d channels, want 4", got)
	}
	if got := int16(binary.BigEndian.Uint16(b[42:44])); got != -3 {
		t.Fatalf("merged transparency must be signalled by the PSD layer count, got %d", got)
	}
	// Skip the three variable-length sections to reach the merged RLE row counts.
	offset := 26
	for range 3 {
		offset += 4 + int(binary.BigEndian.Uint32(b[offset:offset+4]))
	}
	alphaRowBytes := int(binary.BigEndian.Uint16(b[offset+8 : offset+10]))
	if got, err := PackBitsDecode(b[len(b)-alphaRowBytes:], 2); err != nil || !bytes.Equal(got, []byte{127, 127}) {
		t.Fatalf("merged alpha scanline: got %v, error %v", got, err)
	}
}
