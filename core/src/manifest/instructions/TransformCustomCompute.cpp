// ENC-1709 — `transform.customCompute@1` (category data): the ENC-619 escape
// hatch, a sandboxed WGSL compute kernel. It is not a column-expression
// TransformNode, so its inference is the §5.3 sandbox gate plus its declared
// outputs. Ported from ManifestValidator::inferCustomComputeSchema.
#include "TransformV0.hpp"

#include "dc/transform/CustomCompute.hpp"

namespace dc {
namespace detail {

namespace {

ParamSpec bindingSpec(bool output) {
  std::vector<ParamSpec> f = {
      ParamSpec::of("binding", kParamNumber, "The WGSL @binding index."),
      ParamSpec::of("name", kParamString,
                    output ? "The output column name."
                           : "The kernel's name for it (the column when omitted)."),
      ParamSpec::of("column", kParamString,
                    output ? "Alias of `name`." : "The input column it reads."),
      ParamSpec::of("dtype", kParamString, "f32 when omitted.")
          .oneOf({"f32", "f16", "i32", "u32"}),
  };
  if (output) {
    f.push_back(ParamSpec::of("cap", kParamNumber, "The element cap of the output."));
    f.push_back(ParamSpec::of("capElements", kParamNumber, "Alias of `cap`."));
    f.push_back(ParamSpec::of("length", kParamNumber, "Alias of `cap`."));
    f.push_back(ParamSpec::of("variableCardinality", kParamBool,
                              "The kernel writes fewer than `cap` rows."));
  }
  return ParamSpec::of(output ? "output" : "input", kParamObject,
                       output ? "One output binding." : "One input binding.")
      .record(std::move(f));
}

// Every number in the §5.3 spec is a u32 (a binding index, a byte size, a
// workgroup count, an element cap). Bound them ALL in the schema, so a value the
// cast would wrap (4294967297 -> 1) is refused at load instead of reaching the
// sandbox as a small, legal-looking request.
void boundNumbersToU32(ParamSpec& p) {
  if (p.types & kParamNumber) p.intIn(0, 4294967295.0);
  for (auto& f : p.fields) boundNumbersToU32(f);
  if (p.items) boundNumbersToU32(*p.items);
  if (p.entry) boundNumbersToU32(*p.entry);
}

std::uint32_t u32(const rapidjson::Value& o, const char* k, std::uint32_t d = 0) {
  const auto* v = specMember(o, k);
  return v ? static_cast<std::uint32_t>(v->GetDouble()) : d;
}

bool ccColumnDType(CcDType dt, DType& out) {
  switch (dt) {
    case CcDType::F32: case CcDType::F16: out = DType::F32; return true;
    case CcDType::I32: case CcDType::U32: out = DType::I32; return true;
  }
  return false;
}

CcBinding parseBinding(const rapidjson::Value& b, bool output) {
  CcBinding cb;
  cb.binding = u32(b, "binding");
  cb.name = specStr(b, "name");
  cb.column = specStr(b, "column");
  if (cb.name.empty()) cb.name = cb.column;
  parseCcDType(specStr(b, "dtype", "f32"), cb.dtype);  // schema-checked
  cb.access = output ? CcAccess::Write : CcAccess::Read;
  if (output) {
    if (specMember(b, "cap")) cb.capElements = u32(b, "cap");
    else if (specMember(b, "capElements")) cb.capElements = u32(b, "capElements");
    else if (specMember(b, "length")) cb.capElements = u32(b, "length");
    if (const auto* vc = specMember(b, "variableCardinality"))
      cb.variableCardinality = vc->GetBool();
  }
  return cb;
}

}  // namespace

void registerTransformCustomComputeV1(InstructionRegistry& r) {
  V0TransformOp op;
  op.op = "customCompute";
  op.spec =
      ParamSpec::of("customCompute", kParamObject,
                    "{ wgsl, entryPoint?, sharedBytes?, inputs?, outputs?, "
                    "dispatch?, recomputePolicy? } (§5.3).")
          .record({
              ParamSpec::of("wgsl", kParamString,
                            "The kernel source; must carry a static "
                            "@workgroup_size.")
                  .reqId(),
              ParamSpec::of("entryPoint", kParamString, "main when omitted."),
              ParamSpec::of("sharedBytes", kParamNumber, "Workgroup memory bytes."),
              ParamSpec::of("inputs", kParamArray, "Input bindings.")
                  .arrayOf(bindingSpec(false)),
              ParamSpec::of("outputs", kParamArray,
                            "Output bindings; they are the output columns.")
                  .arrayOf(bindingSpec(true)),
              ParamSpec::of("dispatch", kParamObject, "{ x, y, z } workgroups.")
                  .record({ParamSpec::of("x", kParamNumber, "x workgroups."),
                           ParamSpec::of("y", kParamNumber, "y workgroups."),
                           ParamSpec::of("z", kParamNumber, "z workgroups.")}),
              ParamSpec::of("recomputePolicy", kParamObject, "{ onHop }.")
                  .record({ParamSpec::of("onHop", kParamNumber,
                                         "Recompute every N rows instead of "
                                         "every frame.")}),
          });
  boundNumbersToU32(op.spec);
  op.prepare = [](const rapidjson::Value& s, const std::string& id,
                  TransformInfer& out) -> ManifestResult {
    CustomComputeSpec spec;
    spec.id = id;
    spec.wgsl = specStr(s, "wgsl");
    spec.entryPoint = specStr(s, "entryPoint", "main");
    if (!parseWorkgroupSize(spec.wgsl, spec.workgroupX, spec.workgroupY,
                            spec.workgroupZ)) {
      return {ManifestStatus::TransformRejected,
              "customCompute '" + id + "': WGSL has no static @workgroup_size"};
    }
    spec.sharedBytes = u32(s, "sharedBytes");
    if (const auto* ins = specMember(s, "inputs"))
      for (const auto& b : ins->GetArray()) spec.inputs.push_back(parseBinding(b, false));
    if (const auto* outs = specMember(s, "outputs"))
      for (const auto& b : outs->GetArray()) spec.outputs.push_back(parseBinding(b, true));
    if (const auto* d = specMember(s, "dispatch")) {
      spec.dispatchX = u32(*d, "x", spec.dispatchX);
      spec.dispatchY = u32(*d, "y", spec.dispatchY);
      spec.dispatchZ = u32(*d, "z", spec.dispatchZ);
    }
    if (const auto* rp = specMember(s, "recomputePolicy")) {
      if (specMember(*rp, "onHop")) {
        spec.recompute.hop = u32(*rp, "onHop");
        spec.recompute.perFrame = false;
      }
    }

    out = [spec](const std::vector<ManifestModel::Column>& in,
                 const std::vector<ManifestModel::Column>*,
                 std::vector<ManifestModel::Column>& result) -> ManifestResult {
      // Each input binding's column must be a column of the input (§6.1 #1 at the
      // kernel's IO seam). Input lengths are not static, so the per-input byte cap
      // is enforced at dispatch; the output caps are declared and checked now.
      for (const auto& b : spec.inputs) {
        const std::string& col = b.column.empty() ? b.name : b.column;
        bool found = false;
        for (const auto& c : in) found = found || c.name == col;
        if (!found) {
          return {ManifestStatus::DanglingRef,
                  "(customCompute): input column '" + col +
                      "' is not a column of its input",
                  "", ""};
        }
      }
      std::vector<std::uint32_t> inElems(spec.inputs.size(), 0u);
      CcValidation v = validateCustomCompute(spec, inElems);
      if (!v.ok()) {
        return {ManifestStatus::TransformRejected,
                std::string("(customCompute): sandbox rejected (") +
                    toString(v.status) + "): " + v.message};
      }
      for (const auto& o : spec.outputs) {
        ManifestModel::Column c;
        c.name = o.name;
        ccColumnDType(o.dtype, c.dtype);
        result.push_back(c);
      }
      return {};
    };
    return {};
  };
  registerV0Transform(
      r, std::move(op),
      "A sandboxed WGSL compute kernel (§5.3). Its output columns are its declared "
      "output bindings; a kernel over any sandbox limit (workgroup size, "
      "bindings, output caps, ...) is refused at load, never partly run.",
      R"JSON({"version":"dc-manifest/1","id":"ex-transform-customCompute",
"data":{"sources":[{"id":"d","columns":{"x":{"dtype":"f32"},"y":{"dtype":"f32"}}}]},
"transforms":[{"id":"k","in":"d","op":"customCompute","customCompute":{
  "wgsl":"@group(0) @binding(0) var<storage, read> y : array<f32>;\n@group(0) @binding(1) var<storage, read_write> m : array<f32>;\n@compute @workgroup_size(64) fn main() { m[0] = y[0]; }\n",
  "inputs":[{"binding":0,"column":"y","dtype":"f32"}],
  "outputs":[{"binding":1,"name":"m","dtype":"f32","cap":4096}],
  "dispatch":{"x":64,"y":1,"z":1}}}],
"scales":[{"id":"s","type":"linear","domain":[0,1],"range":"width"}],
"marks":[{"id":"p","type":"point","from":"d",
  "encoding":{"x":{"field":"x"},"y":{"field":"y"}}}]})JSON");
}

}  // namespace detail
}  // namespace dc
