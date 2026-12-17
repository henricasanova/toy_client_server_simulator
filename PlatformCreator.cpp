#include <string>
#include <iostream>
#include <simgrid/s4u.hpp>

#include "PlatformCreator.h"

namespace sg4 = simgrid::s4u;

PlatformCreator::PlatformCreator(boost::json::object &config) {
    _config = config;
}

void PlatformCreator::create_platform() {

    // Create the top-level zone
    auto zone = simgrid::s4u::Engine::get_instance()->get_netzone_root();

    // Create the server host
    auto server_core_speed = _config["parameters"].as_object()["server_cpu_speed_flops_per_second"].to_number<double>();
    auto server_host = zone->add_host("server", server_core_speed);
    auto server_core_count = _config["design"].as_object()["num_server_cores"].to_number<int>();
    server_host->set_core_count(server_core_count);

    // Create the server disk
    auto server_disk_write_bandwidth = _config["parameters"].as_object()["server_disk_write_bandwidth_bytes_per_second"].to_number<double>();
    auto server_disk = server_host->add_disk("server_disk", 0.0, server_disk_write_bandwidth);

    // Create the client hosts
    auto num_clients = _config["design"].as_object()["num_clients"].to_number<int>();
    std::vector<simgrid::s4u::Host*> client_hosts;
    client_hosts.reserve(num_clients);
    for (int i=0; i < num_clients; i++) {
        auto client_host = zone->add_host("client_" + std::to_string(i), 0.0);
        client_hosts.push_back(client_host);
    }

    // Create network link
    double bandwidth = _config["parameters"].as_object()["network_bandwidth_bytes_per_second"].to_number<double>();
    auto network_link = zone->add_link("network_link", bandwidth)->set_latency(0)->seal();

    // Add routes
    sg4::LinkInRoute network_link_in_route{network_link};
    for (auto const &h : client_hosts) {
        zone->add_route(server_host, h, {network_link_in_route}, true);
    }

    zone->seal();
}