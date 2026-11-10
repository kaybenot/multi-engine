#include "me/rendering/SkinnedPose.h"

namespace me {

namespace {
SkinPoseSource*& current() {
    static SkinPoseSource* source = nullptr;
    return source;
}
}  // namespace

SkinPoseSource* skinPoseSource() { return current(); }
void setSkinPoseSource(SkinPoseSource* source) { current() = source; }

}  // namespace me
