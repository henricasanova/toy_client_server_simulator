#include <fstream>
#include <iostream>
#include <boost/json.hpp>

#include <simgrid/s4u.hpp>


#include "simulation.h"


void display_help(char *executable_name) {
    std::cerr << "Usage: " << executable_name << " <JSON input file OR string>" << std::endl;
    std::cerr << "JSON schema:" << std::endl;
    std::cerr << R"(
{
  "design": {
    "num_clients": <number of clients>,
    "num_server_cores": <number of server cores>,
    "num_server_workers": <number of server workers>,
    "num_requests_per_client": <number of requests sent by each client>,
    "base_request": {
      "upload_bytes": <number of uploaded bytes per base request>, (e.g., 1000000)
      "compute_flops": <number of computed flops per base request>, (e.g., 1000000)
      "write_bytes": <number of written bytes per base request> (e.g., 1000000)
    },
    "request_size_multipliers": <An array of deterministic, repeating pattern that scales all three demands of each request> (e.g., [1.0, 4.0])
  },
  "parameters": {
    "network_bandwidth_bytes_per_second": <network bandwidth> (e.g., 100000),
    "server_cpu_speed_flops_per_second": <cpu speed> (e.g., 1000000),
    "server_disk_write_bandwidth_bytes_per_second": <disk write bandwidth> (e.g., 1000000)
  }
})" << std::endl;
}

int main(int argc, char **argv) {

    // Check command-line arguments
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <JSON input file OR string>" << std::endl;
        std::cerr << "       " << argv[0] << " --help     Displays usage" << std::endl;
        exit(1);
    }

    // Display help message and exit if --help is the argument
    if (std::string(argv[1]) == "--help") {
        display_help(argv[0]);
        exit(0);
    }

    // Load JSON input
    boost::json::object json_arg;
    try {
        // Read JSON input
        if (argv[1][0] == '{') {
            json_arg = boost::json::parse(argv[1]).as_object();
        } else {
            std::string filepath = argv[1];
            std::ifstream file(filepath);
            if (!file.is_open()) {
                std::cerr << "Failed to open file: " << filepath << std::endl;
                exit(1);
            }
            std::string json_string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            file.close();

            json_arg = boost::json::parse(json_string).as_object();
        }
    } catch (const std::exception &e) {
        std::cerr << "Error: " << e.what() << std::endl;
        exit(1);
    }

    try {
        simgrid::s4u::Engine engine(&argc, argv);
        auto json_output = run_simulation(json_arg);
        std::cout << json_output << std::endl;
    } catch (const std::exception &e) {
        std::cerr << "Simulation error: " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
