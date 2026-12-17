#include "simulation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <simgrid/s4u.hpp>
#include <xbt/log.h>

#include "PlatformCreator.h"

XBT_LOG_NEW_DEFAULT_CATEGORY(toy_client_server_simulator, "Toy client-server simulator");

namespace sg4 = simgrid::s4u;

namespace {

struct RequestSize {
    double multiplier;
    std::uint64_t upload_bytes;
    double compute_flops;
    std::uint64_t write_bytes;
};

struct Settings {
    int num_clients;
    int num_workers;
    int requests_per_client;
    std::vector<RequestSize> request_pattern;

    std::uint64_t total_requests() const {
        return static_cast<std::uint64_t>(num_clients) * requests_per_client;
    }
};

double nonnegative_number(const boost::json::value& value, const char* name) {
    const auto result = value.to_number<double>();
    if (!std::isfinite(result) || result < 0.0)
        throw std::invalid_argument(std::string(name) + " must be finite and nonnegative");
    return result;
}

std::uint64_t scaled_bytes(double base, double multiplier) {
    // SimGrid uses integer byte counts. Round fractional products to the nearest byte.
    const auto result = std::round(static_cast<long double>(base) * multiplier);
    if (!std::isfinite(result) || result < 0 || result >= std::ldexp(1.0L, 64))
        throw std::invalid_argument("A scaled byte count is outside the uint64 range");
    return static_cast<std::uint64_t>(result);
}

Settings read_settings(const boost::json::object& config) {
    const auto& design = config.at("design").as_object();
    Settings settings{
        design.at("num_clients").to_number<int>(),
        design.at("num_server_workers").to_number<int>(),
        design.at("num_requests_per_client").to_number<int>(),
        {}
    };
    if (settings.num_clients < 1 || settings.num_workers < 1 ||
        design.at("num_server_cores").to_number<int>() < 1)
        throw std::invalid_argument("Client, worker, and core counts must be positive");
    if (settings.requests_per_client < 0)
        throw std::invalid_argument("num_requests_per_client must be nonnegative");

    const auto& parameters = config.at("parameters").as_object();
    for (const char* key : {"network_bandwidth_bytes_per_second",
                            "server_cpu_speed_flops_per_second",
                            "server_disk_write_bandwidth_bytes_per_second"}) {
        if (nonnegative_number(parameters.at(key), key) == 0.0)
            throw std::invalid_argument(std::string(key) + " must be positive");
    }

    const auto& base = design.at("base_request").as_object();
    const auto upload = nonnegative_number(base.at("upload_bytes"), "upload_bytes");
    const auto compute = nonnegative_number(base.at("compute_flops"), "compute_flops");
    const auto write = nonnegative_number(base.at("write_bytes"), "write_bytes");
    const auto& multipliers = design.at("request_size_multipliers").as_array();
    if (multipliers.empty())
        throw std::invalid_argument("request_size_multipliers must not be empty");
    for (const auto& value : multipliers) {
        const auto multiplier = nonnegative_number(value, "request_size_multiplier");
        if (!std::isfinite(compute * multiplier))
            throw std::invalid_argument("A scaled computation amount is not finite");
        settings.request_pattern.push_back({multiplier, scaled_bytes(upload, multiplier),
                                           compute * multiplier, scaled_bytes(write, multiplier)});
    }
    return settings;
}

struct Request {
    std::uint64_t id;
    int client_id;
    int client_request_index;
    RequestSize size;
    double submitted_at;
    double upload_completed_at = 0.0;
};

std::string reply_mailbox_name(int client_id) {
    return "reply_" + std::to_string(client_id);
}

struct ServerState {
    std::deque<std::unique_ptr<Request>> ready;
    sg4::MutexPtr mutex = sg4::Mutex::create();
    sg4::ConditionVariablePtr available = sg4::ConditionVariable::create();
    bool all_uploads_received = false;
    boost::json::array completed_requests;

    explicit ServerState(std::uint64_t total_requests) {
        // Stable output order: client ID, then that client's request index.
        completed_requests.resize(total_requests);
    }
};

class Server {
public:
    Server(std::shared_ptr<const Settings> settings, std::shared_ptr<ServerState> state)
        : _settings(std::move(settings)), _state(std::move(state)) {}

    void operator()() const {
        auto host = sg4::this_actor::get_host();
        std::vector<sg4::ActorPtr> workers;
        for (int i = 0; i < _settings->num_workers; ++i) {
            workers.push_back(host->add_actor("Worker_" + std::to_string(i),
                                             [server = *this, i] { server.work(i); }));
        }

        receive_uploads();
        {
            std::unique_lock<sg4::Mutex> lock(*_state->mutex);
            _state->all_uploads_received = true;
        }
        _state->available->notify_all();

        // Keep the server alive until its queue is drained and every reply is sent.
        for (const auto& worker : workers)
            worker->join();
    }

private:
    std::shared_ptr<const Settings> _settings;
    std::shared_ptr<ServerState> _state;

    void receive_uploads() const {
        struct ReceiveSlot {
            Request* payload = nullptr;
            sg4::CommPtr communication;
        };

        const auto total = _settings->total_requests();
        const auto slot_count = std::min<std::uint64_t>(_settings->num_clients, total);
        // Never resize: get_async() stores the address of each slot's payload pointer.
        std::vector<ReceiveSlot> slots(slot_count);
        sg4::ActivitySet pending;
        auto mailbox = sg4::Mailbox::by_name("mb");
        std::uint64_t posted = 0;

        const auto post_receive = [&](ReceiveSlot& slot) {
            slot.communication = mailbox->get_async<Request>(&slot.payload);
            pending.push(slot.communication);
            ++posted;
        };
        for (auto& slot : slots)
            post_receive(slot);

        for (std::uint64_t received = 0; received < total; ++received) {
            // Uploads overlap, and a short upload can become ready before a longer one.
            const auto completed = pending.wait_any();
            auto slot = std::find_if(slots.begin(), slots.end(), [&](const auto& candidate) {
                return candidate.communication.get() == completed.get();
            });
            xbt_assert(slot != slots.end(), "Completed upload has no receive slot");
            std::unique_ptr<Request> request(std::exchange(slot->payload, nullptr));
            xbt_assert(request != nullptr, "Received a null request");
            request->upload_completed_at = sg4::Engine::get_clock();
            slot->communication = nullptr;
            if (posted < total)
                post_receive(*slot);

            {
                std::unique_lock<sg4::Mutex> lock(*_state->mutex);
                _state->ready.push_back(std::move(request));
            }
            _state->available->notify_one();
        }
    }

    void work(int worker_id) const {
        auto disk = sg4::this_actor::get_host()->get_disk_by_name("server_disk");
        while (true) {
            std::unique_ptr<Request> request;
            {
                std::unique_lock<sg4::Mutex> lock(*_state->mutex);
                _state->available->wait(lock, [&] {
                    return !_state->ready.empty() || _state->all_uploads_received;
                });
                if (_state->ready.empty())
                    return;
                request = std::move(_state->ready.front());
                _state->ready.pop_front();
            }

            // No queue lock is held during any simulated resource activity.
            const auto processing_started_at = sg4::Engine::get_clock();
            if (request->size.compute_flops > 0.0) {
                XBT_INFO("Performing computation...");
                sg4::this_actor::execute(request->size.compute_flops);
                XBT_INFO("Computation done!");
            }
            const auto compute_completed_at = sg4::Engine::get_clock();
            if (request->size.write_bytes > 0)
                XBT_INFO("Performing disk write...");
                disk->write(request->size.write_bytes);
                XBT_INFO("Performed disk write!");
            const auto completed_at = sg4::Engine::get_clock();

            boost::json::object event{
                {"request_id", request->id},
                {"client_id", request->client_id},
                {"client_request_index", request->client_request_index},
                {"worker_id", worker_id},
                {"size_multiplier", request->size.multiplier},
                {"upload_bytes", request->size.upload_bytes},
                {"compute_flops", request->size.compute_flops},
                {"write_bytes", request->size.write_bytes},
                {"submitted_at_seconds", request->submitted_at},
                {"upload_completed_at_seconds", request->upload_completed_at},
                {"processing_started_at_seconds", processing_started_at},
                {"compute_completed_at_seconds", compute_completed_at},
                {"completed_at_seconds", completed_at}
            };
            {
                std::unique_lock<sg4::Mutex> lock(*_state->mutex);
                _state->completed_requests.at(request->id) = std::move(event);
            }

            // Ownership returns to the client. The current platform has zero latency;
            // this zero-byte acknowledgment therefore adds no simulated duration.
            auto reply = sg4::Mailbox::by_name(reply_mailbox_name(request->client_id));
            reply->put(request.release(), 0);
        }
    }
};

class Client {
public:
    Client(int client_id, std::shared_ptr<const Settings> settings)
        : _client_id(client_id), _settings(std::move(settings)) {}

    void operator()() const {
        auto server = sg4::Mailbox::by_name("mb");
        auto reply = sg4::Mailbox::by_name(reply_mailbox_name(_client_id));
        for (int i = 0; i < _settings->requests_per_client; ++i) {
            auto request = std::make_unique<Request>();
            request->id = static_cast<std::uint64_t>(_client_id) * _settings->requests_per_client + i;
            request->client_id = _client_id;
            request->client_request_index = i;
            request->size = _settings->request_pattern[i % _settings->request_pattern.size()];
            request->submitted_at = sg4::Engine::get_clock();
            const auto upload_bytes = request->size.upload_bytes;

            // The server takes ownership once its asynchronous receive completes.
            XBT_INFO("Sending a request with %llu bytes", upload_bytes);
            server->put(request.release(), upload_bytes);
            // Upload completion alone is insufficient: wait for computation and disk I/O.
            const auto completed = reply->get_unique<Request>();
            XBT_INFO("Completion ack received");;
            xbt_assert(completed->client_id == _client_id && completed->client_request_index == i,
                       "Received a completion for the wrong request");
        }
    }

private:
    int _client_id;
    std::shared_ptr<const Settings> _settings;
};

} // namespace

boost::json::object run_simulation(boost::json::object& config) {
    const auto settings = std::make_shared<const Settings>(read_settings(config));
    PlatformCreator platform_creator(config);
    platform_creator();

    const auto state = std::make_shared<ServerState>(settings->total_requests());
    auto engine = sg4::Engine::get_instance();
    sg4::Host::by_name("server")->add_actor("Server", Server(settings, state));
    for (int i = 0; i < settings->num_clients; ++i) {
        sg4::Host::by_name("client_" + std::to_string(i))->add_actor(
            "Client_" + std::to_string(i), Client(i, settings));
    }

    const auto started_at = sg4::Engine::get_clock();
    engine->run();
    return {
        {"makespan_seconds", sg4::Engine::get_clock() - started_at},
        {"num_completed_requests", state->completed_requests.size()},
        {"requests", std::move(state->completed_requests)}
    };
}
