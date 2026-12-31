#include "runtime.hpp"

#include <algorithm>
#include <cstring>
#include <system_error>
#include <utility>

// The part of Runtime for sounds: which scene, voice, mesh and sound belongs to which id. All of it is for the Lua thread.
namespace lucid {

Id Runtime::open_audio(const audio::Settings &settings) {
    if (scenes_.size() >= limits_.scenes) return 0;
    const Id id = next_id_++;
    const auto tell = [this](Event::Type type, Id about, std::string text) {
        Event event{type};
        event.id = about;
        event.data = std::move(text);
        emit(std::move(event));
    };
    audio::Listener listener;
    listener.ready = [tell, id](std::string backend) { tell(Event::Type::Ready, id, std::move(backend)); };
    listener.failed = [tell, id](std::string error) { tell(Event::Type::Close, id, std::move(error)); };
    listener.ended = [tell](Id voice) { tell(Event::Type::Close, voice, {}); };
    listener.traced = [this](Id trace, const audio::Trace &result) {
        Event event{Event::Type::Result};
        event.id = trace;
        event.trace = result;
        emit(std::move(event));
    };
    scenes_.emplace(id, Scene{std::make_shared<audio::Engine>(settings, std::move(listener))});
    known_.emplace(id, Known{});
    return id;
}

bool Runtime::close_audio(Id scene) {
    const auto found = scenes_.find(scene);
    if (found == scenes_.end() || found->second.engine == nullptr) return false;
    // the sound card and the simulation need a moment to stop, not in this thread
    std::shared_ptr<audio::Engine> engine = std::move(found->second.engine);
    const auto finish = [this, scene](std::shared_ptr<audio::Engine> &last) {
        last.reset();
        Event event{Event::Type::Close};
        event.id = scene;
        emit(std::move(event));
    };
    try {
        if (workers_ == nullptr) workers_ = std::make_unique<Workers>();
        // the only one that is left, else this thread could be the last to let it go
        auto box = std::make_shared<std::shared_ptr<audio::Engine>>(std::move(engine));
        workers_->run([finish, box](const Workers::Stop &) { finish(*box); });
    } catch (const std::system_error &) {
        finish(engine);
    }
    return true;
}

Id Runtime::decode_audio(std::string_view data) {
    if (!fits(data.size()) || sound_size_ >= limits_.sounds) return 0;
    const std::size_t limit = std::min({std::size_t{2} << 30, limits_.output, limits_.sounds - sound_size_});
    return start(data.size(), [input = std::make_shared<std::string>(data), limit](Event &event, const Workers::Stop &stop) {
        audio::DecodeJob job;
        job.data = *input;
        job.limit = limit;
        job.stop = &stop;
        audio::Decoded result = audio::decode(job);
        event.failed = result.sound == nullptr;
        event.data = std::move(result.error);
        event.sound = std::move(result.sound);
    });
}

Id Runtime::encode_audio(audio::EncodeJob job) {
    if (!fits(job.data.size())) return 0;
    job.limit = std::min(job.limit, limits_.output);
    const std::size_t size = job.data.size();
    return start(size, [input = std::make_shared<std::string>(job.data), job](Event &event, const Workers::Stop &stop) mutable {
        job.data = *input;
        job.stop = &stop;
        audio::Encoded result = audio::encode(job);
        event.failed = !result.error.empty();
        event.data = std::move(event.failed ? result.error : result.data);
    });
}

Id Runtime::create_sound(std::string_view samples, std::uint32_t rate, std::uint32_t channels) {
    if (samples.size() > std::min(limits_.output, limits_.sounds - std::min(sound_size_, limits_.sounds))) return 0;
    auto sound = std::make_shared<audio::Sound>();
    sound->rate = rate;
    sound->channels = channels;
    sound->samples.resize(samples.size() / sizeof(std::int16_t));
    if (!samples.empty()) std::memcpy(sound->samples.data(), samples.data(), sound->size());
    const Id id = next_id_++;
    sound_size_ += sound->size();
    sounds_.emplace(id, std::move(sound));
    return id;
}

const audio::Sound *Runtime::find_sound(Id sound) const {
    const auto found = sounds_.find(sound);
    return found == sounds_.end() ? nullptr : found->second.get();
}

bool Runtime::free_sound(Id sound) {
    const auto found = sounds_.find(sound);
    if (found == sounds_.end()) return false;
    sound_size_ -= found->second->size();
    sounds_.erase(found);
    return true;
}

Id Runtime::add_member(Id scene, Part part, std::size_t triangles) {
    const Id id = next_id_++;
    members_.emplace(id, Member{scene, part, triangles});
    ++member_count_[static_cast<std::size_t>(part)];
    triangles_ += triangles;
    if (part != Part::Mesh) known_.emplace(id, Known{});
    return id;
}

void Runtime::remove_member(Id id) {
    const auto found = members_.find(id);
    if (found == members_.end()) return;
    --member_count_[static_cast<std::size_t>(found->second.part)];
    triangles_ -= found->second.triangles;
    members_.erase(found);
}

audio::Engine *Runtime::find_audio(Part part, Id id) const {
    Id scene = id;
    if (part != Part::Scene) {
        const auto member = members_.find(id);
        if (member == members_.end() || member->second.part != part) return nullptr;
        scene = member->second.scene;
    }
    const auto found = scenes_.find(scene);
    return found == scenes_.end() ? nullptr : found->second.engine.get();
}

Id Runtime::play_audio(Id scene, Id sound, const audio::VoiceSettings &settings) {
    audio::Engine *engine = find_audio(Part::Scene, scene);
    const auto found = sounds_.find(sound);
    if (engine == nullptr || found == sounds_.end() || member_count_[static_cast<std::size_t>(Part::Voice)] >= limits_.voices) return 0;
    const Id id = add_member(scene, Part::Voice);
    engine->play(id, found->second, settings);
    return id;
}

Id Runtime::trace_audio(Id scene, const audio::Vector &from, const audio::Vector &to) {
    audio::Engine *engine = find_audio(Part::Scene, scene);
    if (engine == nullptr || member_count_[static_cast<std::size_t>(Part::Trace)] >= limits_.traces) return 0;
    const Id id = add_member(scene, Part::Trace);
    engine->trace(id, from, to);
    return id;
}

Id Runtime::add_mesh(Id scene, audio::Mesh mesh) {
    audio::Engine *engine = find_audio(Part::Scene, scene);
    const std::size_t triangles = mesh.triangles.size() / 3;
    if (engine == nullptr || member_count_[static_cast<std::size_t>(Part::Mesh)] >= limits_.meshes || triangles > limits_.triangles - std::min(triangles_, limits_.triangles)) return 0;
    const Id id = add_member(scene, Part::Mesh, triangles);
    engine->add(id, std::move(mesh));
    return id;
}

bool Runtime::remove_mesh(Id mesh) {
    audio::Engine *engine = find_audio(Part::Mesh, mesh);
    if (engine == nullptr) return false;
    engine->remove(mesh);
    remove_member(mesh);
    return true;
}

void Runtime::on_audio(Event &event) {
    if (event.sound != nullptr) {
        // others were decoded at the same time
        if (event.sound->size() > limits_.sounds - std::min(sound_size_, limits_.sounds)) {
            event.sound = nullptr;
            event.failed = true;
            event.data = "sound: too many sounds";
            return;
        }
        sound_size_ += event.sound->size();
        sounds_.emplace(event.id, event.sound);
        return;
    }
    const auto scene = scenes_.find(event.id);
    if (scene == scenes_.end()) {
        remove_member(event.id);
        return;
    }
    // it failed: nothing runs in it any more
    close_audio(event.id);
    scenes_.erase(event.id);
    std::vector<Id> members;
    for (const auto &[id, member] : members_) {
        if (member.scene == event.id) members.push_back(id);
    }
    std::sort(members.begin(), members.end());
    for (const Id id : members) {
        const bool silent = members_[id].part == Part::Mesh;
        remove_member(id);
        if (silent) continue;
        Event ended{Event::Type::Close};
        ended.id = id;
        ended.data = event.data;
        emit(std::move(ended));
    }
}

}  // namespace lucid
