#include "me/rendering/DeformedMesh.h"

namespace me {

namespace {
DeformedMeshSource*& current() {
    static DeformedMeshSource* source = nullptr;
    return source;
}
}  // namespace

DeformedMeshSource* deformedMeshSource() { return current(); }
void setDeformedMeshSource(DeformedMeshSource* source) { current() = source; }

}  // namespace me
