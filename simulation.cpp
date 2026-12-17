#include "simulation.h"

#include <iostream>
#include <simgrid/s4u/Actor.hpp>
#include <simgrid/s4u/Engine.hpp>
#include <simgrid/s4u/Mailbox.hpp>
#include <xbt/log.h>

#include "PlatformCreator.h"

XBT_LOG_NEW_DEFAULT_CATEGORY(toy_client_server_simulator, "Toy client-server simulator");


boost::json::object output_trace;

class Server {
public:
    void operator()() {
        auto mailbox = simgrid::s4u::Mailbox::by_name("mb");
        while (true) {
            // Wait for request
            // Process request
            // Record time stamp in output_trace
        }
    }
};

class Client {
public:
    explicit Client(const boost::json::object& config) : _config(config) {}

    void operator()() {
        auto num_requests = _config["design"].as_object()["num_requests_per_client"].to_number<int>();
        for (int i=0; i < num_requests; i++) {
            // Send a request to the server
        }
    }

private:
    boost::json::object _config;
};


boost::json::object run_simulation(boost::json::object& config) {
    // Instantiate the platform
    PlatformCreator platform_creator(config);
    platform_creator();

    // Instantiate the actors
    auto engine = simgrid::s4u::Engine::get_instance();

    simgrid::s4u::Host::by_name("server")->add_actor("Server", Server())->daemonize();

    auto num_clients = boost::json::value_to<int>(config["design"].as_object()["num_clients"]);
    for (int i = 0; i < num_clients; i++) {
        simgrid::s4u::Host::by_name("client_" + std::to_string(i))->add_actor(
            "Client_" + std::to_string(i), Client(config));
    }

    // Run the simulation
    engine->run();

    return output_trace;
}
