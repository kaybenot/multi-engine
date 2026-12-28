#pragma once
// Work of a package that goes on over many frames or on its own thread (a bake), told to the editor: it is listed among the
// running tasks (editor_state, editor_wait until = 'tasksDone'), and an editor in the background does not close itself for
// want of use while it runs (docs/design/agent-mode.md, "Editors nobody uses any more").
//
//   LongWork work_{"Baking lightmaps"};
//   void update(float) override { ...; work_.running(bake_ != nullptr); }  // every frame, main thread
#include <string>
#include <vector>

namespace me::editor {

class LongWork {
public:
    explicit LongWork(std::string name) : name_(std::move(name)) {}
    ~LongWork() { running(false); }
    LongWork(const LongWork&) = delete;
    LongWork& operator=(const LongWork&) = delete;

    void running(bool now);
    // The names of what runs now.
    static std::vector<std::string> all();

private:
    std::string name_;
    bool running_ = false;
};

}  // namespace me::editor
