#pragma once
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Pure-C++ minimal ONNX opset-13 protobuf builders for CI testing of PaddleEngine
// without external model weights or network access (#2364).
// - buildSyntheticDetOnnx(): [1, 3, H, W] -> [1, 1, H, W] (Conv 1x1 + Sigmoid)
//   detecting dark/dark-colored ink blocks on a white background.
// - buildSyntheticRecOnnx(): [1, 3, 48, W] -> [1, T, 5] (ReduceMean + AvgPool + Conv + Squeeze + Transpose + Softmax)
//   decoding BGR colors into CTC tokens: blank(white), 'H'(dark red), 'I'(dark green), 'O'(black), ' '(dark blue).
// - buildWrongRankOnnx(): valid ONNX graph with unexpected 2D output shape (fail-closed shape guard test).
namespace putgd::ocr::testmodels {
namespace detail {

inline void appendVarint(std::string& out, uint64_t v) {
 while (v >= 0x80) {
  out.push_back(char((v & 0x7Fu) | 0x80u));
  v >>= 7;
 }
 out.push_back(char(v));
}

inline void appendTag(std::string& out, uint32_t field, uint32_t wireType) {
 appendVarint(out, (uint64_t(field) << 3) | wireType);
}

inline void appendBytes(std::string& out, uint32_t field, const std::string& data) {
 appendTag(out, field, 2);
 appendVarint(out, data.size());
 out.append(data);
}

inline void appendInt64(std::string& out, uint32_t field, int64_t v) {
 appendTag(out, field, 0);
 appendVarint(out, uint64_t(v));
}

inline void appendFloat32(std::string& out, uint32_t field, float v) {
 appendTag(out, field, 5);
 uint32_t bits = 0;
 std::memcpy(&bits, &v, sizeof(bits));
 for (int i = 0; i < 4; ++i) out.push_back(char((bits >> (8 * i)) & 0xFFu));
}

inline std::string makeDimValue(int64_t v) {
 std::string d;
 appendInt64(d, 1, v);
 return d;
}

inline std::string makeDimParam(const std::string& name) {
 std::string d;
 appendBytes(d, 2, name);
 return d;
}

inline std::string makeValueInfo(const std::string& name, int32_t elemType, const std::vector<std::string>& dims) {
 std::string shape;
 for (const auto& d : dims) appendBytes(shape, 1, d);
 std::string tensorType;
 appendInt64(tensorType, 1, elemType);
 appendBytes(tensorType, 2, shape);
 std::string typeProto;
 appendBytes(typeProto, 1, tensorType);
 std::string vi;
 appendBytes(vi, 1, name);
 appendBytes(vi, 2, typeProto);
 return vi;
}

inline std::string makeFloatTensor(const std::string& name, const std::vector<int64_t>& dims, const std::vector<float>& values) {
 std::string t;
 for (int64_t d : dims) appendInt64(t, 1, d);
 appendInt64(t, 2, 1); // TensorProto.FLOAT
 for (float v : values) appendFloat32(t, 4, v);
 appendBytes(t, 8, name);
 return t;
}

inline std::string makeInt64Tensor(const std::string& name, const std::vector<int64_t>& dims, const std::vector<int64_t>& values) {
 std::string t;
 for (int64_t d : dims) appendInt64(t, 1, d);
 appendInt64(t, 2, 7); // TensorProto.INT64
 for (int64_t v : values) appendInt64(t, 7, v);
 appendBytes(t, 8, name);
 return t;
}

inline std::string makeAttrInt(const std::string& name, int64_t val) {
 std::string a;
 appendBytes(a, 1, name);
 appendInt64(a, 3, val);
 appendInt64(a, 20, 2); // AttributeProto.INT
 return a;
}

inline std::string makeAttrInts(const std::string& name, const std::vector<int64_t>& vals) {
 std::string a;
 appendBytes(a, 1, name);
 for (int64_t v : vals) appendInt64(a, 8, v); // AttributeProto.ints = field 8
 appendInt64(a, 20, 7); // AttributeProto.INTS
 return a;
}

inline std::string makeNode(const std::string& opType,
                            const std::string& name,
                            const std::vector<std::string>& inputs,
                            const std::vector<std::string>& outputs,
                            const std::vector<std::string>& attrs = {}) {
 std::string n;
 for (const auto& in : inputs) appendBytes(n, 1, in);
 for (const auto& out : outputs) appendBytes(n, 2, out);
 appendBytes(n, 3, name);
 appendBytes(n, 4, opType);
 for (const auto& a : attrs) appendBytes(n, 5, a);
 return n;
}

inline QByteArray wrapModel(const std::string& graphProto, int64_t opset = 13) {
 std::string opsetProto;
 appendInt64(opsetProto, 2, opset);
 std::string model;
 appendInt64(model, 1, 7); // ir_version = 7
 appendBytes(model, 7, graphProto);
 appendBytes(model, 8, opsetProto);
 return QByteArray(model.data(), qsizetype(model.size()));
}

} // namespace detail

inline QByteArray buildSyntheticDetOnnx() {
 using namespace detail;
 std::string g;
 appendBytes(g, 1, makeNode("Conv", "det_conv", {"x", "w", "b"}, {"conv_out"}));
 appendBytes(g, 1, makeNode("Sigmoid", "det_sig", {"conv_out"}, {"y"}));
 appendBytes(g, 2, "synthetic_det");
 appendBytes(g, 5, makeFloatTensor("w", {1, 3, 1, 1}, {-1.0f / 3.0f, -1.0f / 3.0f, -1.0f / 3.0f}));
 appendBytes(g, 5, makeFloatTensor("b", {1}, {0.0f}));
 appendBytes(g, 11, makeValueInfo("x", 1, {makeDimValue(1), makeDimValue(3), makeDimParam("H"), makeDimParam("W")}));
 appendBytes(g, 12, makeValueInfo("y", 1, {makeDimValue(1), makeDimValue(1), makeDimParam("H"), makeDimParam("W")}));
 return wrapModel(g, 13);
}

inline QByteArray buildSyntheticRecOnnx(int64_t fixedWidth = 0, bool duplicateBatch = false) {
 using namespace detail;
 // Classes: 0=blank(white), 1='H'(dark red), 2='I'(dark green), 3='O'(black), 4=' '(dark blue).
 // Input channels are BGR normalized to [-1, 1].
 const std::vector<float> weights{
     +4.0f, +4.0f, +4.0f, // 0: blank (white)
     -5.0f, -5.0f, +8.0f, // 1: 'H' (high R, low G/B)
     -5.0f, +8.0f, -5.0f, // 2: 'I' (high G, low R/B)
     -6.0f, -6.0f, -6.0f, // 3: 'O' (dark black, robust to DBNet vertical padding)
     +8.0f, -5.0f, -5.0f, // 4: ' ' (high B, low R/G)
 };
 const std::vector<float> bias{-6.0f, -3.0f, -3.0f, +2.0f, -3.0f};

 std::string g;
 appendBytes(g, 1, makeNode("ReduceMean", "rec_mean_h", {"x"}, {"rm"}, {makeAttrInts("axes", {2}), makeAttrInt("keepdims", 1)}));
 appendBytes(g, 1, makeNode("AveragePool", "rec_pool", {"rm"}, {"pool"}, {makeAttrInts("kernel_shape", {1, 8}), makeAttrInts("strides", {1, 8})}));
 appendBytes(g, 1, makeNode("Conv", "rec_conv", {"pool", "w", "b"}, {"logits4d"}));
 appendBytes(g, 1, makeNode("Squeeze", "rec_squeeze", {"logits4d", "sq_axes"}, {"logits3d"}));
 appendBytes(g, 1, makeNode("Transpose", "rec_transpose", {"logits3d"}, {"logits_ntc"}, {makeAttrInts("perm", {0, 2, 1})}));
 if (duplicateBatch) {
  appendBytes(g, 1, makeNode("Softmax", "rec_softmax", {"logits_ntc"}, {"prob"}, {makeAttrInt("axis", 2)}));
  appendBytes(g, 1, makeNode("Concat", "rec_dup_batch", {"prob", "prob"}, {"y"}, {makeAttrInt("axis", 0)}));
 } else {
  appendBytes(g, 1, makeNode("Softmax", "rec_softmax", {"logits_ntc"}, {"y"}, {makeAttrInt("axis", 2)}));
 }
 appendBytes(g, 2, "synthetic_rec");
 appendBytes(g, 5, makeFloatTensor("w", {5, 3, 1, 1}, weights));
 appendBytes(g, 5, makeFloatTensor("b", {5}, bias));
 appendBytes(g, 5, makeInt64Tensor("sq_axes", {1}, {2}));
 const std::string batchInDim = duplicateBatch ? makeDimParam("N") : makeDimValue(1);
 const std::string widthDim = fixedWidth > 0 ? makeDimValue(fixedWidth) : makeDimParam("W");
 appendBytes(g, 11, makeValueInfo("x", 1, {batchInDim, makeDimValue(3), makeDimValue(48), widthDim}));
 const std::string batchOutDim = duplicateBatch ? makeDimParam("N2") : makeDimValue(1);
 appendBytes(g, 12, makeValueInfo("y", 1, {batchOutDim, makeDimParam("T"), makeDimValue(5)}));
 return wrapModel(g, 13);
}

inline QByteArray buildWrongRankOnnx() {
 using namespace detail;
 // Valid ONNX model taking [1, 3, H, W] -> ReduceMean(axes=[2,3], keepdims=0) -> 2D [1, 3]
 // (invalid output rank for both det and rec, verifying fail-closed tensor shape validation).
 std::string g;
 appendBytes(g, 1, makeNode("ReduceMean", "bad_rank", {"x"}, {"y"}, {makeAttrInts("axes", {2, 3}), makeAttrInt("keepdims", 0)}));
 appendBytes(g, 2, "wrong_rank");
 appendBytes(g, 11, makeValueInfo("x", 1, {makeDimValue(1), makeDimValue(3), makeDimParam("H"), makeDimParam("W")}));
 appendBytes(g, 12, makeValueInfo("y", 1, {makeDimValue(1), makeDimValue(3)}));
 return wrapModel(g, 13);
}

inline QByteArray buildSyntheticDict() {
 return QByteArray("H\nI\nO\n \n");
}

inline bool writeSyntheticModelDir(const QString& dirPath) {
 QDir dir(dirPath);
 if (!dir.exists() && !QDir().mkpath(dirPath)) return false;
 const auto write = [&](const QString& name, const QByteArray& bytes) {
  QFile f(dir.filePath(name));
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  return f.write(bytes) == bytes.size();
 };
 return write(QStringLiteral("det.onnx"), buildSyntheticDetOnnx()) &&
        write(QStringLiteral("rec.onnx"), buildSyntheticRecOnnx()) &&
        write(QStringLiteral("ppocrv5_en_dict.txt"), buildSyntheticDict());
}

} // namespace putgd::ocr::testmodels
