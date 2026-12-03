// The Rust crate's JSON side by side with the Go's (ATT-96): TestCompareJSON decodes
// generated answers into each of the package's records (and lists of them) as the client
// does, and writes request bodies as it does, and writes the cases and the Go's results into
// CMP_DIR, for the Rust crate's compare test (rust/src/compare.rs) to decode and write the
// same and compare. Skipped unless CMP_DIR is set; README.md says how to run it.

package forgejo

import (
	"bytes"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"math/rand/v2"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
	"unicode"
	"unicode/utf8"
)

type cmpDecode struct {
	Type string `json:"type"`
	Body string `json:"body"` // hex
	Err  string `json:"err"`
	Out  string `json:"out"` // json.Marshal of what was filled
}

type cmpEncode struct {
	In  string `json:"in"` // a body's value as JSON text
	Out string `json:"out"`
}

var cmpTypes = []any{Comment{}, Commit{}, CommitInfo{}, Issue{}, Job{}, Label{}, PR{}, Release{}, Repo{},
	Review{}, Run{}, Runner{}, RunnerJob{}, Status{}, Step{}, Tag{}, TimelineEvent{}, WorkflowRun{}}

var cmpStrings = []string{"", "a", "queue", "main", "Hello, world", "<b>&amp;</b>", `q\"uote`, `back\\slash`,
	`été`, `\ud800`, `\udc00x`, `😀`, "\xff", "\xc3", "dégât", " ", `\n\t`, "2026-12-03T10:00:00Z",
	"2026-12-03T10:00:00.5+02:00", "abc123def"}

func cmpWrong(r *rand.Rand) string {
	return []string{"null", "5", `"s"`, "true", "[]", "{}", "1.5", "-0", "1e400", `[1,"a"]`, `{"a":1}`}[r.IntN(11)]
}

// cmpKey is a field's JSON name as written, or in another case now and then.
func cmpKey(r *rand.Rand, name string) string {
	switch r.IntN(10) {
	case 0:
		return strings.ToUpper(name)
	case 1:
		return strings.ToLower(name)
	case 2:
		rs := []rune(name)
		if len(rs) > 0 {
			rs[0] = unicode.ToUpper(rs[0])
		}
		return string(rs)
	}
	return name
}

func cmpGen(r *rand.Rand, t reflect.Type, depth int) string {
	if r.IntN(15) == 0 || depth > 6 {
		return cmpWrong(r)
	}
	switch t.Kind() {
	case reflect.Pointer:
		if r.IntN(3) == 0 {
			return "null"
		}
		return cmpGen(r, t.Elem(), depth+1)
	case reflect.Struct:
		var fields []string
		for i := range t.NumField() {
			f := t.Field(i)
			if !f.IsExported() || r.IntN(6) == 0 {
				continue
			}
			name, _, _ := strings.Cut(f.Tag.Get("json"), ",")
			if name == "-" {
				continue
			}
			if name == "" {
				name = f.Name
			}
			fields = append(fields, fmt.Sprintf("%q:%s", cmpKey(r, name), cmpGen(r, f.Type, depth+1)))
			if r.IntN(20) == 0 {
				fields = append(fields, fmt.Sprintf("%q:%s", name, cmpGen(r, f.Type, depth+1)))
			}
		}
		if r.IntN(8) == 0 {
			fields = append(fields, `"unknown_key":{"x":[1,2]}`)
		}
		r.Shuffle(len(fields), func(i, j int) { fields[i], fields[j] = fields[j], fields[i] })
		return "{" + strings.Join(fields, ",") + "}"
	case reflect.Slice:
		if r.IntN(5) == 0 {
			return "null"
		}
		var xs []string
		for n := r.IntN(4); n > 0; n-- {
			xs = append(xs, cmpGen(r, t.Elem(), depth+1))
		}
		return "[" + strings.Join(xs, ",") + "]"
	case reflect.Map:
		var xs []string
		for n := r.IntN(3); n > 0; n-- {
			xs = append(xs, fmt.Sprintf("%q:%s", cmpStrings[r.IntN(4)], cmpGen(r, t.Elem(), depth+1)))
		}
		return "{" + strings.Join(xs, ",") + "}"
	case reflect.String:
		return `"` + cmpStrings[r.IntN(len(cmpStrings))] + `"`
	case reflect.Bool:
		return []string{"true", "false"}[r.IntN(2)]
	case reflect.Int, reflect.Int64, reflect.Int32, reflect.Uint, reflect.Uint64:
		return []string{"0", "1", "-1", "42", "9007199254740993", "9223372036854775807", "9223372036854775808", "1.0", "1e3", "-0", "007"}[r.IntN(11)]
	case reflect.Float64, reflect.Float32:
		return []string{"0", "1.5", "-0.0", "1e308", "3", "2.5e-3"}[r.IntN(6)]
	case reflect.Interface:
		return cmpWrong(r)
	}
	return "null"
}

// cmpDamage cuts a body short, adds to it, or empties it now and then.
func cmpDamage(r *rand.Rand, body string) string {
	switch r.IntN(25) {
	case 0:
		return body[:r.IntN(len(body)+1)]
	case 1:
		return body + []string{" trailing", "\n{}", "  ", "]"}[r.IntN(4)]
	case 2:
		return []string{"", "  ", "nul", "[", `{"a":`}[r.IntN(5)]
	}
	return body
}

// cmpBodyValue is a request body's value: strings Go escapes, integers, nesting.
func cmpBodyValue(r *rand.Rand, depth int) string {
	switch k := r.IntN(8); {
	case k < 3 || depth > 3:
		// Only text both sides read alike as input: no broken UTF-8, no lone surrogate.
		for {
			if s := cmpStrings[r.IntN(len(cmpStrings))]; utf8.ValidString(s) && !strings.Contains(s, `\ud8`) && !strings.Contains(s, `\udc`) {
				return `"` + s + `"`
			}
		}
	case k == 3:
		return []string{"0", "1", "-7", "123456789012", "true", "false", "null"}[r.IntN(7)]
	case k == 4:
		var xs []string
		for n := r.IntN(3); n > 0; n-- {
			xs = append(xs, cmpBodyValue(r, depth+1))
		}
		return "[" + strings.Join(xs, ",") + "]"
	}
	var xs []string
	for n := 1 + r.IntN(4); n > 0; n-- {
		key := []string{"title", "body", "head", "base", "Do", "merge_when_checks_succeed", "labels", "z", "a", "<k>", "é"}[r.IntN(11)]
		xs = append(xs, fmt.Sprintf("%q:%s", key, cmpBodyValue(r, depth+1)))
	}
	return "{" + strings.Join(xs, ",") + "}"
}

func TestCompareJSON(t *testing.T) {
	dir := os.Getenv("CMP_DIR")
	if dir == "" {
		t.Skip("CMP_DIR not set")
	}
	r := rand.New(rand.NewPCG(96, 99))
	var decodes []cmpDecode
	for _, sample := range cmpTypes {
		for _, typ := range []reflect.Type{reflect.TypeOf(sample), reflect.SliceOf(reflect.TypeOf(sample))} {
			for range 80 {
				body := cmpDamage(r, cmpGen(r, typ, 0))
				v := reflect.New(typ)
				err := json.NewDecoder(bytes.NewReader([]byte(body))).Decode(v.Interface())
				out, merr := json.Marshal(v.Elem().Interface())
				if merr != nil {
					t.Fatal(merr)
				}
				c := cmpDecode{Type: typ.String(), Body: hex.EncodeToString([]byte(body)), Out: string(out)}
				if err != nil {
					c.Err = err.Error()
				}
				decodes = append(decodes, c)
			}
		}
	}
	var encodes []cmpEncode
	for range 400 {
		in := cmpBodyValue(r, 0)
		var v any
		if err := json.Unmarshal([]byte(in), &v); err != nil {
			t.Fatal(in, err)
		}
		out, err := json.Marshal(v)
		if err != nil {
			t.Fatal(err)
		}
		encodes = append(encodes, cmpEncode{In: in, Out: string(out)})
	}
	write := func(name string, v any) {
		b, err := json.Marshal(v)
		if err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(dir, name), b, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	write("decode.json", decodes)
	write("encode.json", encodes)
	t.Logf("%d decodes and %d bodies written to %s", len(decodes), len(encodes), dir)
}
