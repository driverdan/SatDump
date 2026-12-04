#include "json.hpp"
#include "core/exception.h"
#include <fstream>
#include <filesystem>
#include <iterator>

nlohmann::ordered_json loadJsonFile(std::string path)
{
    nlohmann::ordered_json j;

    if (std::filesystem::exists(path))
    {
        std::ifstream istream(path);
        istream >> j;
        istream.close();
    }

    return j;
}

void saveJsonFile(std::string path, nlohmann::ordered_json j)
{
    std::ofstream ostream(path);
    ostream << j.dump(4);
    ostream.close();
}

void saveCborFile(std::string path, nlohmann::ordered_json j)
{
    std::ofstream ostream(path);
    auto v = nlohmann::json::to_cbor(j);
    ostream.write((char *)v.data(), v.size());
    ostream.close();
}

nlohmann::ordered_json merge_json_diffs(nlohmann::ordered_json master, nlohmann::ordered_json diff)
{
    nlohmann::ordered_json output = master;

    for (nlohmann::detail::iteration_proxy_value<nlohmann::detail::iter_impl<nlohmann::ordered_json>> cfg : diff.items())
    {
        if (master.contains(cfg.key()) && cfg.value().is_null())
            output.erase(cfg.key());
        else if (master.contains(cfg.key()) && cfg.value().is_object())
            output[cfg.key()] = merge_json_diffs(master[cfg.key()], cfg.value());
        else
            output[cfg.key()] = cfg.value();
    }

    return output;
}

nlohmann::ordered_json perform_json_diff(nlohmann::ordered_json master, nlohmann::ordered_json modified)
{
    nlohmann::ordered_json diff;

    // Look for items that have changed
    for (nlohmann::detail::iteration_proxy_value<nlohmann::detail::iter_impl<nlohmann::ordered_json>> cfg : modified.items())
    {
        if (master[cfg.key()] != cfg.value())
        {
            if (cfg.value().is_object())
            {
                nlohmann::ordered_json objDiff = perform_json_diff(master[cfg.key()], cfg.value());
                if (!objDiff.is_null())
                    diff[cfg.key()] = objDiff;
            }
            else
                diff[cfg.key()] = cfg.value();
        }
    }

    // Look for items that have been removed
    for (nlohmann::detail::iteration_proxy_value<nlohmann::detail::iter_impl<nlohmann::ordered_json>> cfg : master.items())
        if(!modified.contains(cfg.key()))
            diff[cfg.key()] = nullptr;

    return diff;
}

nlohmann::ordered_json loadCborFile(std::string path)
{
    // Read file. A stream that failed to open never reaches EOF, so check it first
    std::ifstream in_file(path, std::ios::binary);
    if (!in_file.is_open() || std::filesystem::is_directory(path))
        throw satdump_exception("Couldn't open CBOR file " + path);
    std::vector<uint8_t> cbor_data((std::istreambuf_iterator<char>(in_file)), std::istreambuf_iterator<char>());
    in_file.close();
    return nlohmann::json::from_cbor(cbor_data);
}
