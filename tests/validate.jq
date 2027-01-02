# Validator for the JSON Schema keywords that schemas/result.schema.json uses.
# Prints every violation; an unknown keyword is a violation too, so nothing is silently skipped.
def kind: if type == "number" then (if . == floor then "integer" else "number" end) else type end;
def anchored: sub("^\\^"; "\\A") | sub("\\$$"; "\\z");

def check($s; $at):
  . as $v
  | ($s | keys_unsorted - ["$schema", "$id", "title", "description", "type", "const", "enum", "required",
      "properties", "additionalProperties", "propertyNames", "minProperties", "maxProperties", "items",
      "minItems", "maxItems", "uniqueItems", "minLength", "maxLength", "pattern", "format", "minimum", "maximum"]
     | .[] | "\($at): unsupported keyword \(.)"),
    (select($s.type != null and kind != $s.type and ($s.type == "number" and kind == "integer" | not))
     | "\($at): expected \($s.type)"),
    (select($s | has("const")) | select($v != $s.const) | "\($at): not the constant"),
    (select($s.enum != null) | select($s.enum | any(. == $v) | not) | "\($at): not in the enum"),
    (select(type == "object")
     | (($s.required // [])[] | . as $r | select($v | has($r) | not) | "\($at): missing \($r)"),
       (select(length < ($s.minProperties // 0) or length > ($s.maxProperties // infinite))
        | "\($at): number of properties"),
       (keys_unsorted[] as $k
        | (select($s.propertyNames != null) | $k | check($s.propertyNames; "\($at) name \($k)")),
          (if ($s.properties // {}) | has($k) then $v[$k] | check($s.properties[$k]; "\($at).\($k)")
           elif $s.additionalProperties == false then "\($at): unexpected \($k)"
           elif ($s.additionalProperties | type) == "object"
           then $v[$k] | check($s.additionalProperties; "\($at).\($k)")
           else empty end))),
    (select(type == "array")
     | (select(length < ($s.minItems // 0) or length > ($s.maxItems // infinite)) | "\($at): number of items"),
       (select($s.uniqueItems == true and (unique | length) != length) | "\($at): repeated items"),
       (select($s.items != null) | to_entries[] | .key as $i | .value | check($s.items; "\($at)[\($i)]"))),
    (select(type == "string")
     | (select(length < ($s.minLength // 0) or length > ($s.maxLength // infinite)) | "\($at): length"),
       (select($s.pattern != null and (test($s.pattern | anchored) | not)) | "\($at): pattern"),
       (select($s.format == "date-time"
               and (test("\\A\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d(\\.\\d+)?(Z|[+-]\\d\\d:\\d\\d)\\z") | not))
        | "\($at): date-time")),
    (select(type == "number")
     | (select($s.minimum != null and . < $s.minimum) | "\($at): below the minimum"),
       (select($s.maximum != null and . > $s.maximum) | "\($at): above the maximum"));

[check($schema[0]; "$")] | if length == 0 then true else (.[] | debug | empty), false end
