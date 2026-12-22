package narrative

import (
	"math"
	"strings"
	"unicode"

	"prism-t/internal/dom"
)

// DetectedLanguage describes the automatically inferred source language of text or a comic page.
type DetectedLanguage struct {
	Code       string  `json:"code"`
	Name       string  `json:"name"`
	Script     string  `json:"script"`
	Confidence float64 `json:"confidence"`
}

// Common traditional-only Chinese characters (subset of high-frequency forms distinct from Simplified).
var traditionalIndicators = map[rune]bool{
	'這': true, '說': true, '們': true, '為': true, '會': true, '來': true, '時': true, '國': true,
	'對': true, '個': true, '過': true, '麼': true, '還': true, '沒': true, '讓': true, '從': true,
	'經': true, '發': true, '開': true, '關': true, '問': true, '題': true, '學': true, '實': true,
	'體': true, '見': true, '點': true, '頭': true, '長': true, '門': true, '話': true, '語': true,
	'機': true, '車': true, '東': true, '書': true, '買': true, '賣': true, '錢': true, '愛': true,
	'覺': true, '氣': true, '電': true, '應': true, '該': true, '當': true, '與': true, '給': true,
	'聽': true, '寫': true, '請': true, '謝': true, '錯': true, '難': true, '離': true,
	'進': true, '邊': true, '達': true, '運': true, '動': true, '變': true, '無': true, '萬': true,
	'幾': true, '業': true, '義': true, '認': true, '識': true, '記': true, '試': true, '證': true,
}

// Common simplified-only Chinese characters (high-frequency forms distinct from Traditional).
var simplifiedIndicators = map[rune]bool{
	'这': true, '说': true, '们': true, '为': true, '会': true, '来': true, '时': true, '国': true,
	'对': true, '个': true, '过': true, '么': true, '还': true, '没': true, '让': true, '从': true,
	'经': true, '发': true, '开': true, '关': true, '问': true, '题': true, '学': true, '实': true,
	'体': true, '见': true, '点': true, '头': true, '长': true, '门': true, '话': true, '语': true,
	'机': true, '车': true, '东': true, '书': true, '买': true, '卖': true, '钱': true, '爱': true,
	'觉': true, '气': true, '电': true, '应': true, '该': true, '当': true, '与': true, '给': true,
	'听': true, '写': true, '请': true, '谢': true, '错': true, '难': true, '离': true, '进': true,
	'边': true, '达': true, '运': true, '动': true, '变': true, '无': true, '万': true, '几': true,
	'业': true, '义': true, '认': true, '识': true, '记': true, '试': true, '证': true,
}

var latinStopwords = map[string]map[string]bool{
	"en": {
		"the": true, "and": true, "you": true, "that": true, "this": true, "with": true, "for": true,
		"are": true, "not": true, "but": true, "what": true, "have": true, "from": true, "they": true,
		"was": true, "were": true, "will": true, "would": true, "there": true, "their": true, "about": true,
		"just": true, "know": true, "don": true, "can": true, "all": true, "here": true, "she": true, "his": true,
	},
	"es": {
		"que": true, "los": true, "las": true, "por": true, "para": true, "con": true, "una": true,
		"uno": true, "pero": true, "como": true, "más": true, "mas": true, "está": true, "esta": true,
		"estoy": true, "eres": true, "son": true, "del": true, "todo": true, "nada": true, "aquí": true,
		"porque": true, "cuando": true, "quién": true, "qué": true, "muy": true, "también": true,
	},
	"fr": {
		"les": true, "des": true, "une": true, "est": true, "dans": true, "pour": true, "pas": true,
		"que": true, "qui": true, "avec": true, "sur": true, "mais": true, "vous": true, "nous": true,
		"tout": true, "plus": true, "être": true, "fait": true, "comme": true, "cette": true, "bien": true,
		"aussi": true, "très": true, "suis": true, "où": true, "quoi": true, "donc": true,
	},
	"de": {
		"der": true, "die": true, "das": true, "und": true, "ist": true, "nicht": true, "ich": true,
		"sie": true, "ein": true, "eine": true, "mit": true, "auf": true, "für": true, "von": true,
		"dem": true, "den": true, "sich": true, "auch": true, "aber": true, "wir": true, "was": true,
		"sind": true, "wie": true, "noch": true, "wenn": true, "hier": true, "doch": true,
	},
	"pt": {
		"não": true, "nao": true, "que": true, "com": true, "uma": true, "para": true, "por": true,
		"mais": true, "como": true, "mas": true, "você": true, "voce": true, "isso": true, "está": true,
		"estou": true, "muito": true, "também": true, "então": true, "aqui": true, "tudo": true, "seu": true,
	},
	"it": {
		"che": true, "non": true, "per": true, "una": true, "con": true, "sono": true, "della": true,
		"delle": true, "questo": true, "questa": true, "anche": true, "come": true, "tutto": true,
		"molto": true, "dove": true, "quando": true, "perché": true, "così": true, "sei": true, "gli": true,
	},
}

// DetectSourceLanguage infers the primary language of text using Unicode script distribution
// and lightweight lexical cues. Deterministic and allocation-light.
func DetectSourceLanguage(text string) DetectedLanguage {
	trimmed := strings.TrimSpace(text)
	if trimmed == "" {
		return DetectedLanguage{Code: "und", Name: "Unknown", Script: "Unknown", Confidence: 0}
	}

	var (
		hiragana, katakana, hangul, han int
		latin, cyrillic, arabic, thai   int
		tradHits, simpHits              int
		vietnameseDiacritics            int
		totalLetters                    int
	)

	for _, r := range trimmed {
		if !unicode.IsLetter(r) {
			continue
		}
		totalLetters++
		switch {
		case unicode.In(r, unicode.Hiragana):
			hiragana++
		case unicode.In(r, unicode.Katakana):
			katakana++
		case unicode.In(r, unicode.Hangul):
			hangul++
		case unicode.In(r, unicode.Han):
			han++
			if traditionalIndicators[r] {
				tradHits++
			}
			if simplifiedIndicators[r] {
				simpHits++
			}
		case unicode.In(r, unicode.Cyrillic):
			cyrillic++
		case unicode.In(r, unicode.Arabic):
			arabic++
		case unicode.In(r, unicode.Thai):
			thai++
		case unicode.In(r, unicode.Latin):
			latin++
			if isVietnameseRune(r) {
				vietnameseDiacritics++
			}
		}
	}

	if totalLetters == 0 {
		return DetectedLanguage{Code: "und", Name: "Unknown", Script: "Unknown", Confidence: 0}
	}

	kana := hiragana + katakana
	cjkTotal := kana + han + hangul

	// Japanese: presence of Hiragana or Katakana is a decisive signal even alongside Kanji.
	if kana > 0 && float64(kana+han)/float64(totalLetters) >= 0.35 {
		conf := math.Min(0.99, 0.72+0.27*float64(kana)/float64(max(1, kana+han))+0.10*float64(kana+han)/float64(totalLetters))
		if kana >= 3 {
			conf = math.Max(conf, 0.90)
		}
		return DetectedLanguage{Code: "ja", Name: "Japanese", Script: "Jpan", Confidence: roundConf(conf)}
	}

	// Korean: Hangul syllables/jamo.
	if hangul > 0 && float64(hangul)/float64(totalLetters) >= 0.30 {
		conf := math.Min(0.99, 0.75+0.24*float64(hangul)/float64(totalLetters))
		return DetectedLanguage{Code: "ko", Name: "Korean", Script: "Hang", Confidence: roundConf(conf)}
	}

	// Chinese: Han characters without Kana or Hangul.
	if han > 0 && float64(han)/float64(totalLetters) >= 0.35 && cjkTotal == han {
		conf := math.Min(0.96, 0.70+0.25*float64(han)/float64(totalLetters))
		if tradHits > simpHits && tradHits >= 1 {
			return DetectedLanguage{Code: "zh-Hant", Name: "Chinese (Traditional)", Script: "Hant", Confidence: roundConf(conf)}
		}
		if simpHits > tradHits && simpHits >= 1 {
			return DetectedLanguage{Code: "zh-Hans", Name: "Chinese (Simplified)", Script: "Hans", Confidence: roundConf(conf)}
		}
		return DetectedLanguage{Code: "zh", Name: "Chinese", Script: "Hani", Confidence: roundConf(math.Min(conf, 0.88))}
	}

	// Cyrillic (Russian default).
	if cyrillic > 0 && float64(cyrillic)/float64(totalLetters) >= 0.50 {
		conf := math.Min(0.95, 0.75+0.20*float64(cyrillic)/float64(totalLetters))
		return DetectedLanguage{Code: "ru", Name: "Russian", Script: "Cyrl", Confidence: roundConf(conf)}
	}

	// Arabic.
	if arabic > 0 && float64(arabic)/float64(totalLetters) >= 0.50 {
		conf := math.Min(0.95, 0.75+0.20*float64(arabic)/float64(totalLetters))
		return DetectedLanguage{Code: "ar", Name: "Arabic", Script: "Arab", Confidence: roundConf(conf)}
	}

	// Thai.
	if thai > 0 && float64(thai)/float64(totalLetters) >= 0.50 {
		conf := math.Min(0.97, 0.80+0.17*float64(thai)/float64(totalLetters))
		return DetectedLanguage{Code: "th", Name: "Thai", Script: "Thai", Confidence: roundConf(conf)}
	}

	// Latin script languages.
	if latin > 0 && float64(latin)/float64(totalLetters) >= 0.45 {
		if vietnameseDiacritics >= 2 || (vietnameseDiacritics >= 1 && float64(vietnameseDiacritics)/float64(latin) >= 0.08) {
			return DetectedLanguage{Code: "vi", Name: "Vietnamese", Script: "Latn", Confidence: 0.90}
		}
		return detectLatinLanguage(trimmed)
	}

	return DetectedLanguage{Code: "und", Name: "Unknown", Script: "Unknown", Confidence: 0.25}
}

// DetectPageSourceLanguage infers the dominant source language across all non-kept-original text nodes on a page.
func DetectPageSourceLanguage(nodes []dom.TextNode) DetectedLanguage {
	var sb strings.Builder
	for _, n := range nodes {
		if n.KeepOriginal {
			continue
		}
		if s := strings.TrimSpace(n.SourceText); s != "" {
			sb.WriteString(s)
			sb.WriteByte('\n')
		}
	}
	return DetectSourceLanguage(sb.String())
}

func detectLatinLanguage(text string) DetectedLanguage {
	words := strings.FieldsFunc(strings.ToLower(text), func(r rune) bool {
		return !unicode.IsLetter(r)
	})
	scores := map[string]int{
		"en": 0, "es": 0, "fr": 0, "de": 0, "pt": 0, "it": 0,
	}
	for _, w := range words {
		for lang, table := range latinStopwords {
			if table[w] {
				scores[lang]++
			}
		}
	}
	// Language-specific character bonuses.
	for _, r := range text {
		switch r {
		case 'ñ', 'Ñ', '¿', '¡':
			scores["es"] += 3
		case 'ß', 'ä', 'ö', 'ü', 'Ä', 'Ö', 'Ü':
			scores["de"] += 2
		case 'ç', 'Ç', 'œ', 'Œ', 'ê', 'î', 'ô', 'û', 'è', 'à':
			scores["fr"] += 1
		case 'ã', 'õ', 'Ã', 'Õ':
			scores["pt"] += 3
		}
	}

	bestLang := "en"
	bestScore := scores["en"]
	secondScore := 0
	for _, lang := range []string{"es", "fr", "de", "pt", "it"} {
		sc := scores[lang]
		if sc > bestScore {
			secondScore = bestScore
			bestScore = sc
			bestLang = lang
		} else if sc > secondScore {
			secondScore = sc
		}
	}

	names := map[string]string{
		"en": "English",
		"es": "Spanish",
		"fr": "French",
		"de": "German",
		"pt": "Portuguese",
		"it": "Italian",
	}
	conf := 0.65
	if bestScore > 0 {
		margin := float64(bestScore-secondScore) / float64(max(1, bestScore))
		conf = math.Min(0.95, 0.70+0.15*margin+0.03*float64(min(bestScore, 5)))
	}
	return DetectedLanguage{
		Code:       bestLang,
		Name:       names[bestLang],
		Script:     "Latn",
		Confidence: roundConf(conf),
	}
}

func isVietnameseRune(r rune) bool {
	switch r {
	case 'ă', 'Ă', 'đ', 'Đ', 'ơ', 'Ơ', 'ư', 'Ư',
		'ạ', 'Ạ', 'ả', 'Ả', 'ấ', 'Ấ', 'ầ', 'Ầ', 'ẩ', 'Ẩ', 'ẫ', 'Ẫ', 'ậ', 'Ậ',
		'ắ', 'Ắ', 'ằ', 'Ằ', 'ẳ', 'Ẳ', 'ẵ', 'Ẵ', 'ặ', 'Ặ',
		'ẹ', 'Ẹ', 'ẻ', 'Ẻ', 'ẽ', 'Ẽ', 'ế', 'Ế', 'ề', 'Ề', 'ể', 'Ể', 'ễ', 'Ễ', 'ệ', 'Ệ',
		'ỉ', 'Ỉ', 'ị', 'Ị', 'ọ', 'Ọ', 'ỏ', 'Ỏ',
		'ố', 'Ố', 'ồ', 'Ồ', 'ổ', 'Ổ', 'ỗ', 'Ỗ', 'ộ', 'Ộ',
		'ớ', 'Ớ', 'ờ', 'Ờ', 'ở', 'Ở', 'ỡ', 'Ỡ', 'ợ', 'Ợ',
		'ụ', 'Ụ', 'ủ', 'Ủ', 'ứ', 'Ứ', 'ừ', 'Ừ', 'ử', 'Ử', 'ữ', 'Ữ', 'ự', 'Ự',
		'ỳ', 'Ỳ', 'ỵ', 'Ỵ', 'ỷ', 'Ỷ', 'ỹ', 'Ỹ':
		return true
	}
	return false
}

func roundConf(v float64) float64 {
	return math.Round(v*100) / 100
}
