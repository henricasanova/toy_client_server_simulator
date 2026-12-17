#ifndef TOY_SIMULATOR_PLATFORMCREATOR_H
#define TOY_SIMULATOR_PLATFORMCREATOR_H

#include <boost/json.hpp>

class PlatformCreator {

public:
    PlatformCreator(boost::json::object &config);

    void operator()() {
        this->create_platform();
    }

private:
    boost::json::object _config;
    void create_platform();

};


#endif //TOY_SIMULATOR_PLATFORMCREATOR_H
