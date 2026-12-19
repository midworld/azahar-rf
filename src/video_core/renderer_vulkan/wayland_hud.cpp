// Licensed under GPLv2 or any later version
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/wayland_hud.h"
#ifdef RF_PRESENTATION_TIME
#include "rf-presentation-time.h"
#endif

namespace Frontend {
namespace {
using Clock = std::chrono::steady_clock;
u32 Milliseconds() {
    return static_cast<u32>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                Clock::now().time_since_epoch()).count());
}

// High word: observation time, low word: mean interval in microseconds.
std::atomic<u64> output{};
std::atomic<std::shared_ptr<const WaylandHud::Bitmap>> pixels;

const char* Endpoint() {
    static const auto path = std::getenv("AZAHAR_HUD_SOCKET");
    return path && path[0] == '/' && std::strlen(path) < sizeof(sockaddr_un::sun_path)
               ? path
               : nullptr;
}

#ifdef RF_PRESENTATION_TIME
class Presentation final : public WaylandHud {
    wl_display* display;
    wl_event_queue* queue{};
    wl_registry* registry{};
    wp_presentation* protocol{};
    u32 global_id{};
    // Bound resource use even when a surface stops receiving callbacks.
    std::array<struct wp_presentation_feedback*, 16> pending{};
    std::array<u64, 256> stamps{};
    size_t first{}, count{};

    static void ClockId(void*, wp_presentation*, u32) {}
    static void Global(void* data, wl_registry* reg, u32 id, const char* name, u32 version) {
        auto& self = *static_cast<Presentation*>(data);
        if (self.protocol || !version || std::strcmp(name, "wp_presentation") != 0)
            return;
        self.protocol = static_cast<wp_presentation*>(
            wl_registry_bind(reg, id, &wp_presentation_interface, 1));
        if (self.protocol) {
            static const wp_presentation_listener listener{ClockId};
            wp_presentation_add_listener(self.protocol, &listener, data);
            self.global_id = id;
        }
    }
    static void Removed(void* data, wl_registry*, u32 id) {
        auto& self = *static_cast<Presentation*>(data);
        if (self.protocol && self.global_id == id)
            self.Clear();
    }
    void Clear() {
        for (auto& item : pending) {
            if (item)
                wp_presentation_feedback_destroy(item);
            item = nullptr;
        }
        if (protocol)
            wp_presentation_destroy(protocol);
        protocol = nullptr;
        count = 0;
        output.store(0, std::memory_order_relaxed);
    }
    static void Sync(void*, struct wp_presentation_feedback*, wl_output*) {}
    static void Retire(void* data, struct wp_presentation_feedback* feedback) {
        for (auto& slot : static_cast<Presentation*>(data)->pending) {
            if (slot == feedback) {
                slot = nullptr;
                wp_presentation_feedback_destroy(feedback);
                return;
            }
        }
    }
    static void Presented(void* data, struct wp_presentation_feedback* feedback, u32 hi, u32 lo, u32 ns,
                          u32, u32, u32, u32) {
        Retire(data, feedback);
        auto& self = *static_cast<Presentation*>(data);
        self.Observe(((u64{hi} << 32) | lo) * 1000000000ULL + ns);
    }
    void Observe(u64 ns) {
        if (count && ns <= stamps[(first + count - 1) % stamps.size()])
            return;
        while (count && (count == stamps.size() || ns - stamps[first] > 1400000000ULL)) {
            first = (first + 1) % stamps.size();
            --count;
        }
        stamps[(first + count) % stamps.size()] = ns;
        ++count;
        if (count >= 3) {
            const auto interval = (ns - stamps[first]) / ((count - 1) * 1000);
            output.store((u64{Milliseconds()} << 32) | interval, std::memory_order_relaxed);
        }
    }

public:
    explicit Presentation(wl_display* d) : display{d} {
        queue = wl_display_create_queue(display);
        if (!queue)
            return;
        auto* wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
        if (!wrapper)
            return;
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);
        registry = wl_display_get_registry(wrapper);
        wl_proxy_wrapper_destroy(wrapper);
        static const wl_registry_listener listener{Global, Removed};
        if (registry)
            wl_registry_add_listener(registry, &listener, this);
    }
    ~Presentation() override {
        Clear();
        if (registry)
            wl_registry_destroy(registry);
        if (queue)
            wl_event_queue_destroy(queue);
    }
    void BeforePresent(void* surface) override {
        // Qt reads the connection. Never wait for a roundtrip or dispatch Qt's queue.
        if (!registry || wl_display_dispatch_queue_pending(display, queue) < 0 ||
            !surface || !protocol)
            return;
        static const wp_presentation_feedback_listener listener{Sync, Presented, Retire};
        for (auto& slot : pending) {
            if (!slot) {
                slot = wp_presentation_feedback(protocol, static_cast<wl_surface*>(surface));
                if (slot)
                    wp_presentation_feedback_add_listener(slot, &listener, this);
                return;
            }
        }
    }
};
#endif
} // namespace

std::unique_ptr<WaylandHud> WaylandHud::Create(void* display) {
#ifdef RF_PRESENTATION_TIME
    if (Endpoint() && display)
        return std::make_unique<Presentation>(static_cast<wl_display*>(display));
#endif
    return {};
}

bool WaylandHud::Enabled() {
    return Endpoint() != nullptr;
}

void WaylandHud::SetBitmap(std::shared_ptr<const Bitmap> bitmap) {
    pixels.store(std::move(bitmap));
}

std::shared_ptr<const WaylandHud::Bitmap> WaylandHud::CurrentBitmap() {
    return pixels.load();
}

void WaylandHud::Publish(double game_fps, double speed) {
    const char* path = Endpoint();
    if (!path)
        return;
    const int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd == -1)
        return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path, std::strlen(path) + 1);
    const auto rate = [](double value) -> u32 {
        return std::isfinite(value) && value >= 0 && value < 10000
                   ? static_cast<u32>(std::lround(value)) : 0xffffffffu;
    };
    const auto latest = output.load(std::memory_order_relaxed);
    const u32 now = Milliseconds();
    const u32 interval = now - static_cast<u32>(latest >> 32) < 1500 ? static_cast<u32>(latest) : 0;
    const u32 packet[]{now, rate(game_fps), rate(speed * 100), interval};
    sendto(fd, packet, sizeof(packet), MSG_DONTWAIT | MSG_NOSIGNAL,
           reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
    close(fd);
}
} // namespace Frontend
