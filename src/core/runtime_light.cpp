#include "light.hpp"
#include "runtime.hpp"

#include <memory>
#include <shared_mutex>
#include <string>

// The part of Runtime for baked light. The scenes are only touched by jobs, the Lua thread never waits for one.
namespace lucid {

struct Runtime::LightScene {
    std::shared_mutex mutex;  // many can ask for light, a change needs it for itself
    light::Baker baker;
};

Id Runtime::open_light() {
    if (lights_.size() >= limits_.lights) return 0;
    const Id id = next_id_++;
    lights_.emplace(id, std::make_shared<LightScene>());
    return id;
}

bool Runtime::close_light(Id scene) {
    const auto found = lights_.find(scene);
    if (found == lights_.end()) return false;
    found->second->baker.stop();
    lights_.erase(found);
    return true;
}

Id Runtime::change_light(Id scene, std::string_view records) {
    const auto found = lights_.find(scene);
    if (found == lights_.end() || !fits(records.size())) return 0;
    return start(records.size(), [scene = found->second, input = std::make_shared<std::string>(records)](Event &event, const Workers::Stop &) {
        const std::unique_lock lock(scene->mutex);
        event.failed = !scene->baker.change(*input);
        if (event.failed) event.data = "the changes are broken or there are too many triangles";
    });
}

Id Runtime::bake_light(Id scene, std::string_view samples) {
    const auto found = lights_.find(scene);
    if (found == lights_.end() || !fits(samples.size())) return 0;
    return start(samples.size(), [scene = found->second, input = std::make_shared<std::string>(samples)](Event &event, const Workers::Stop &) {
        const std::shared_lock lock(scene->mutex);
        event.failed = !scene->baker.bake(*input, event.data);
        if (event.failed) event.data = "the pixels are broken";
    });
}

}  // namespace lucid
