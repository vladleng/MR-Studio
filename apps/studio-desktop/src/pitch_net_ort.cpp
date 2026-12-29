#include <Utils/OnnxRuntime.h>
#include <onnxruntime_c_api.h>

// Studio links the packaged CPU runtime directly. No plug-in DLL search,
// manual Ort::InitApi, or global runtime teardown.
bool OnnxRuntime::initialise(juce::String* errorMessage) {
    const auto* base = OrtGetApiBase();
    if (base && base->GetApi(ORT_API_VERSION)) return true;
    if (errorMessage) *errorMessage = "Incompatible MR Pitch ONNX Runtime CPU API";
    return false;
}
