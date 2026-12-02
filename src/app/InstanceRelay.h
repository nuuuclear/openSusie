#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

class InstanceRelay {
public:
    enum class Result {
        Primary,
        Forwarded,
        Failed
    };

    InstanceRelay();
    ~InstanceRelay();

    InstanceRelay(const InstanceRelay&) = delete;
    InstanceRelay& operator=(const InstanceRelay&) = delete;

    Result startOrForward(const std::vector<std::string>& paths);
    void setHandler(std::function<void(const std::vector<std::string>&)> handler);
    void stop();

private:
    struct State;
    std::shared_ptr<State> state;
};
