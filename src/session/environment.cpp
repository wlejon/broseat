#include "broseat/session.h"
#include "common/close_fds.h"
#include "common/utils.h"
#include "dbus/bus.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace broseat {

namespace {

bool valid_env_name(const std::string& name) {
    if (name.empty()) return false;
    unsigned char c0 = static_cast<unsigned char>(name[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return false;
    for (unsigned char c : name) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool fallback_import_environment(const std::vector<std::string>& var_names, std::string* error) {
    if (var_names.empty()) return true;

    std::vector<std::string> args = {"systemctl", "--user", "import-environment", "--"};
    for (const auto& name : var_names) {
        if (!valid_env_name(name)) {
            if (error) *error = "invalid environment variable name: " + name;
            return false;
        }
        args.push_back(name);
    }

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);

    const int fd_limit = detail::inherited_fd_limit();
    pid_t pid = ::fork();
    if (pid < 0) {
        if (error) *error = "fork failed for systemctl import-environment";
        return false;
    }
    if (pid == 0) {
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > 2) ::close(devnull);
        }
        // Nothing of the session's (seat, DRM, D-Bus) reaches systemctl.
        detail::close_inherited_fds(fd_limit);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            if (error) *error = "waitpid failed for systemctl import-environment";
            return false;
        }
    }
    int ret = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (ret != 0) {
        if (error) *error = "systemctl --user import-environment failed with code " + std::to_string(ret);
        return false;
    }
    return true;
}

}  // namespace

bool export_environment(
    const std::vector<std::pair<std::string, std::string>>& vars,
    std::string* error) {
    if (vars.empty()) return true;

    std::vector<std::string> assignments;
    std::vector<std::string> var_names;
    assignments.reserve(vars.size());
    var_names.reserve(vars.size());

    for (const auto& [name, val] : vars) {
        if (name.empty()) continue;
        if (!valid_env_name(name) || val.find('\0') != std::string::npos) {
            if (error) *error = "invalid environment variable name or value: " + name;
            return false;
        }
        utils::set_env(name, val);
        assignments.push_back(name + "=" + val);
        var_names.push_back(name);
    }
    if (assignments.empty()) return true;

    std::string dbus_err;
    auto user_bus = dbus::Bus::open_user(&dbus_err);
    if (user_bus) {
        if (user_bus->call_string_array(
                "org.freedesktop.systemd1",
                "/org/freedesktop/systemd1",
                "org.freedesktop.systemd1.Manager",
                "SetEnvironment",
                assignments,
                &dbus_err)) {
            return true;
        }
    }

    // Fallback to systemctl --user import-environment
    return fallback_import_environment(var_names, error ? error : nullptr);
}

bool export_environment(
    const std::vector<std::string>& var_names,
    std::string* error) {
    if (var_names.empty()) return true;

    std::vector<std::pair<std::string, std::string>> vars;
    vars.reserve(var_names.size());
    for (const auto& name : var_names) {
        const char* val = std::getenv(name.c_str());
        vars.emplace_back(name, val ? val : "");
    }
    return export_environment(vars, error);
}

bool unset_environment(
    const std::vector<std::string>& var_names,
    std::string* error) {
    if (var_names.empty()) return true;

    for (const auto& name : var_names) {
        if (!valid_env_name(name)) {
            if (error) *error = "invalid environment variable name: " + name;
            return false;
        }
        ::unsetenv(name.c_str());
    }

    std::string dbus_err;
    auto user_bus = dbus::Bus::open_user(&dbus_err);
    if (user_bus) {
        if (user_bus->call_string_array(
                "org.freedesktop.systemd1",
                "/org/freedesktop/systemd1",
                "org.freedesktop.systemd1.Manager",
                "UnsetEnvironment",
                var_names,
                &dbus_err)) {
            return true;
        }
    }

    if (error) {
        *error = dbus_err.empty() ? "failed to unset environment" : dbus_err;
    }
    return false;
}

}  // namespace broseat
