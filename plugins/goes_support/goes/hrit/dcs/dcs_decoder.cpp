#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <fstream>
#include <filesystem>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include "dcs_decoder.h"
#include "core/config.h"
#include "common/utils.h"
#include "core/plugin.h"
#include "utils/http.h"
#include "xrit/transport/crc_table.h"
#include "nlohmann/json_utils.h"
#include "logger.h"
#include "core/resources.h"
#include "init.h"

#include "../module_goes_lrit_data_decoder.h"

namespace goes
{
    namespace hrit
    {
        // A BCD UTC time of 7 bytes: year of the century, day of the year, hour, minute, second
        // and millisecond, the last digit first
        inline std::string bcdDateToString(uint8_t *data)
        {
            // The day of the year goes in tm_mday, and is turned into a date by timegm(). The time
            // is UTC: mktime() would take it as local time, and read tm_isdst.
            struct tm timestruct = {};
            timestruct.tm_year = ((data[6] & 0xf0) >> 4) * 10 + (data[6] & 0x0f) + 100;
            timestruct.tm_mon = 0;
            timestruct.tm_mday = ((data[5] & 0xf0) >> 4) * 100 + (data[5] & 0x0f) * 10 + ((data[4] & 0xf0) >> 4);
            timestruct.tm_hour = (data[4] & 0x0f) * 10 + ((data[3] & 0xf0) >> 4);
            timestruct.tm_min = (data[3] & 0x0f) * 10 + ((data[2] & 0xf0) >> 4);
            timestruct.tm_sec = (data[2] & 0x0f) * 10 + ((data[1] & 0xf0) >> 4);
            int ms = (data[1] & 0x0f) * 100 + ((data[0] & 0xf0) >> 4) * 10 + (data[0] & 0x0f);

            char return_buffer[20];
            time_t timevalue = timegm(&timestruct);
#ifdef _WIN32
            gmtime_s(&timestruct, &timevalue);
#else
            gmtime_r(&timevalue, &timestruct);
#endif
            strftime(return_buffer, 20, "%Y-%m-%d %H:%M:%S", &timestruct);
            return std::string(return_buffer) + "." + std::to_string(ms);
        }

        // These bytes as text if they are all printable ASCII, otherwise in hex, so that a damaged
        // field does not put bytes that are not UTF-8 in the JSON
        static std::string printableOrHex(const uint8_t *data, size_t size)
        {
            if (std::all_of(data, data + size, [](uint8_t c) { return c >= 0x20 && c < 0x7f; }))
                return std::string(data, data + size);
            std::stringstream hex_stream;
            hex_stream << std::hex << std::setfill('0');
            for (size_t i = 0; i < size; i++)
                hex_stream << std::setw(2) << +data[i];
            return hex_stream.str();
        }

        // The first line of a file, without its line ending
        static std::string firstLine(const std::string &data)
        {
            std::string line = data.substr(0, data.find('\n'));
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            return line;
        }

        static bool isHexAddress(const std::string &address)
        {
            if (address.size() != 8)
                return false;
            for (char c : address)
                if (!std::isxdigit((unsigned char)c))
                    return false;
            return true;
        }

        bool isPdtFile(const std::string &data)
        {
            // Fixed width lines, with the DCP address at 6 and the data format at 42 (see loadDCPs())
            std::string line = firstLine(data);
            return line.size() > 42 && isHexAddress(line.substr(6, 8));
        }

        bool isHadsFile(const std::string &data)
        {
            // '|' separated lines, starting with the DCP address, of at least 10 fields (see loadDCPs())
            std::string line = firstLine(data);
            size_t fields = std::count(line.begin(), line.end(), '|') + 1;
            return fields >= 10 && isHexAddress(line.substr(0, line.find('|')));
        }

        std::string safeDCSFileName(const std::string &name)
        {
            std::string safe = name;
            for (char &c : safe)
                if (!(std::isalnum((unsigned char)c) && (unsigned char)c < 0x80) && c != '-' && c != '_' && c != '.')
                    c = '_';
            if (!safe.empty() && safe[0] == '.')
                safe[0] = '_';
            return safe;
        }

        void GOESLRITDataDecoderModule::updateDCPs(DCPUpdateEvent)
        {
            // Runs on the task scheduler thread, where an exception would end the program
            try
            {
                downloadDCPs();
            }
            catch (std::exception &e)
            {
                logger->error("Could not update the PDTs and HADS data for DCS processing: %s", e.what());
            }
        }

        void GOESLRITDataDecoderModule::downloadDCPs()
        {
            const std::string pdt_path = satdump::user_path + "/PDTS_COMPRESSED.txt";
            const std::string hads_path = satdump::user_path + "/all_dcp_defs.txt";
            bool update_success = true;
            bool this_success = false;
            std::string file_data;

            // The downloads are saved next to the files in use, which they only replace once DCPs
            // could be read from them: files that pass the checks below but from which no DCP can
            // be read must not be loaded at the next start, nor delay the next update (#635)
            logger->info("Updating PDTs and HADS data for DCS processing...");

            // This runs on the task scheduler thread, so the config is only used under its mutex (#638)
            std::vector<std::string> pdt_urls, hads_urls;
            {
                std::lock_guard<std::recursive_mutex> lock(satdump::satdump_cfg.mtx);
                pdt_urls = satdump::satdump_cfg.main_cfg["plugin_settings"]["goes_support"]["pdt_urls"].get<std::vector<std::string>>();
                hads_urls = satdump::satdump_cfg.main_cfg["plugin_settings"]["goes_support"]["hads_urls"].get<std::vector<std::string>>();
            }

            for (std::string& pdt_url : pdt_urls)
            {
                file_data = "";
                if (satdump::perform_http_request(pdt_url, file_data) == 0)
                {
                    if (!isPdtFile(file_data))
                    {
                        logger->warn("%s is not a PDT file, ignoring it", pdt_url.c_str());
                        continue;
                    }

                    std::ofstream save_pdts(pdt_path + ".new", std::ios::binary);
                    save_pdts << file_data;
                    save_pdts.close();
                    this_success = true;
                    break;
                }
            }

            if (!this_success)
            {
                logger->warn("Unable to download PDTs!");
                update_success = false;
            }

            this_success = false;
            for (std::string& hads_url : hads_urls)
            {
                file_data = "";
                if (satdump::perform_http_request(hads_url, file_data) == 0)
                {
                    if (!isHadsFile(file_data))
                    {
                        logger->warn("%s is not a HADS file, ignoring it", hads_url.c_str());
                        continue;
                    }

                    std::ofstream save_hads(hads_path + ".new", std::ios::binary);
                    save_hads << file_data;
                    save_hads.close();
                    this_success = true;
                    break;
                }
            }

            if (!this_success)
            {
                logger->warn("Unable to download HADS data!");
                update_success = false;
            }

            // The new list is read in full before it replaces the one in use, which is never
            // emptied or changed: the decoder may be reading its DCPs meanwhile (#635)
            DCPList new_dcps;
            if (update_success)
            {
                new_dcps = readDCPs(pdt_path + ".new", hads_path + ".new");
                if (new_dcps.empty())
                    logger->warn("No DCP could be read from the updated PDTs and HADS data, keeping the current ones");
            }

            if (!new_dcps.empty())
            {
                std::filesystem::rename(pdt_path + ".new", pdt_path);
                std::filesystem::rename(hads_path + ".new", hads_path);

                {
                    std::lock_guard<std::recursive_mutex> lock(satdump::satdump_cfg.mtx);
                    satdump::satdump_cfg.main_cfg["plugin_settings"]["goes_support"]["last_pdt_update"] = time(NULL);
                    satdump::satdump_cfg.saveUser();
                }

                // The old list is freed once dcp_mtx is released
                std::lock_guard<std::mutex> lock(dcp_mtx);
                dcp_list.swap(new_dcps);
            }
            else
            {
                std::error_code ec;
                std::filesystem::remove(pdt_path + ".new", ec);
                std::filesystem::remove(hads_path + ".new", ec);
            }
        }

        void GOESLRITDataDecoderModule::initDCS()
        {
            if (!parse_dcs)
                return;

            if(shef_codes.empty())
                shef_codes = loadJsonFile(resources::getResourcePath("dcs/shef_codes.json"));

            loadDCPs();

            // An update of another decoder may be recording last_pdt_update meanwhile
            time_t last_update, update_interval;
            {
                std::lock_guard<std::recursive_mutex> lock(satdump::satdump_cfg.mtx);
                last_update = satdump::satdump_cfg.main_cfg["plugin_settings"]["goes_support"]["last_pdt_update"].get<time_t>();
                update_interval = satdump::satdump_cfg.main_cfg["plugin_settings"]["goes_support"]["update_interval"].get<time_t>();
            }
            if (update_interval != -1)
                satdump::taskScheduler->add_task("goes_dcp_updater", std::make_shared<DCPUpdateEvent>(), last_update, update_interval);
        }

        // This PDT line with each UTF-8 character in a single byte. The PDT is fixed width in
        // characters, not bytes, so a description with a character that is not ASCII moved every
        // field after it (#635). The first byte of such a character is kept: it is not ASCII
        // either, so the text fields drop it as before. A byte that does not begin a whole UTF-8
        // character is kept as a character of its own.
        static std::string pdtColumns(const std::string &line)
        {
            std::string columns;
            columns.reserve(line.size());
            for (size_t i = 0; i < line.size();)
            {
                uint8_t lead = line[i];
                size_t length = 1;
                if ((lead & 0xe0) == 0xc0)
                    length = 2;
                else if ((lead & 0xf0) == 0xe0)
                    length = 3;
                else if ((lead & 0xf8) == 0xf0)
                    length = 4;

                size_t read = 1;
                while (read < length && i + read < line.size() && ((uint8_t)line[i + read] & 0xc0) == 0x80)
                    read++;

                columns.push_back(line[i]);
                i += read == length ? length : 1;
            }
            return columns;
        }

        void GOESLRITDataDecoderModule::loadDCPs()
        {
            {
                std::lock_guard<std::mutex> lock(dcp_mtx);
                if (!dcp_list.empty())
                    return;
            }

            // Read without holding dcp_mtx, which the decoder takes for each DCS message
            DCPList new_dcps = readDCPs(satdump::user_path + "/PDTS_COMPRESSED.txt", satdump::user_path + "/all_dcp_defs.txt");

            std::lock_guard<std::mutex> lock(dcp_mtx);
            if (dcp_list.empty())
                dcp_list = std::move(new_dcps);
        }

        GOESLRITDataDecoderModule::DCPList GOESLRITDataDecoderModule::readDCPs(const std::string &pdt_path, const std::string &hads_path)
        {
            DCPList dcps;

            if (std::filesystem::exists(pdt_path))
            {
                logger->info("Loading PDTs...");
                uint16_t field_offsets[] = { 0, 6, 14, 15, 18, 19, 22, 28, 34, 38, 42, 43, 45, 46,
                    47, 78, 85, 93, 94, 108, 124, 125, 126, 132, 156, 176, 196, 226, 237, 238, 239 };

                std::ifstream read_pdts(pdt_path);
                std::string file_line;
                size_t bad_lines = 0;
                std::string first_error;
                while (std::getline(read_pdts, file_line))
                {
                    try
                    {
                        const std::string pdt_line = pdtColumns(file_line);

                        // A line must reach the data format field. Every field after it is checked before use.
                        if (pdt_line.size() <= field_offsets[10])
                            throw std::runtime_error("line too short");

                        std::shared_ptr<DCP> new_dcp = std::make_shared<DCP>();

                        // Agency
                        new_dcp->agency = pdt_line.substr(0, 6);

                        // Transmit interval and window (scheduled transmissions only)
                        if (pdt_line[field_offsets[2]] == 'S' || pdt_line[field_offsets[2]] == 'D')
                        {
                            new_dcp->transmit_interval = std::stoi(pdt_line.substr(field_offsets[7], 2)) * 3600 + 
                                std::stoi(pdt_line.substr(field_offsets[7] + 2, 2)) * 60 + 
                                std::stoi(pdt_line.substr(field_offsets[7] + 4, 2));
                            new_dcp->transmit_window = std::stoi(pdt_line.substr(field_offsets[8], 2)) * 60 +
                                std::stoi(pdt_line.substr(field_offsets[8] + 2, 2));
                        }

                        // Data format
                        new_dcp->data_format = pdt_line[field_offsets[10]];

                        // State
                        if (pdt_line.size() >= field_offsets[11])
                            new_dcp->state = pdt_line.substr(field_offsets[11], 2);

                        // Description
                        if (pdt_line.size() >= field_offsets[14])
                        {
                            int desc_last_pos = 0;
                            for (uint16_t last_pos = field_offsets[14]; last_pos < field_offsets[15] && last_pos < pdt_line.size(); last_pos++)
                                if (pdt_line[last_pos] != ' ')
                                    desc_last_pos = last_pos;
                            if (desc_last_pos != 0)
                            {
                                new_dcp->description = pdt_line.substr(field_offsets[14], desc_last_pos - field_offsets[14] + 1);
                                new_dcp->description.erase(std::remove_if(new_dcp->description.begin(), new_dcp->description.end(),
                                    [](char &c) {return !(*((uint8_t*)&c) < 128); }), new_dcp->description.end());
                            }
                        }

                        // Lat and Lon
                        // This is supposed to be in Degrees, Minutes, and seconds, but some PDTs report it as a decimal.
                        // Often does not report correctly for West or East. These are all upstream errors.
                        if (pdt_line.size() >= field_offsets[17])
                        {
                            // Correct format
                            if (pdt_line[field_offsets[16] + 1] == '0' || (pdt_line[field_offsets[16] + 1] == '1' && pdt_line[field_offsets[16] + 2] < '9'))
                            {
                                new_dcp->lat = std::stof(pdt_line.substr(field_offsets[15] + 1, 2));
                                new_dcp->lat += std::stof(pdt_line.substr(field_offsets[15] + 3, 2)) / 60.0f;
                                new_dcp->lat += std::stof(pdt_line.substr(field_offsets[15] + 5, 2)) / 3600.0f;

                                new_dcp->lon = std::stof(pdt_line.substr(field_offsets[16] + 1, 3));
                                new_dcp->lon += std::stof(pdt_line.substr(field_offsets[16] + 4, 2)) / 60.0f;
                                new_dcp->lon += std::stof(pdt_line.substr(field_offsets[16] + 6, 2)) / 3600.0f;
                            }

                            // Please fix your PDT (but we'll try anyway)
                            else
                            {
                                new_dcp->lat = std::stof(pdt_line.substr(field_offsets[15] + 1, 6)) / 10e3;
                                new_dcp->lon = std::stof(pdt_line.substr(field_offsets[16] + 1, 7)) / 10e4;
                            }

                            if (pdt_line[field_offsets[15]] == '-')
                                new_dcp->lat *= -1;
                            if (pdt_line[field_offsets[16]] == '-')
                                new_dcp->lon *= -1;
                        }

                        // Transmitter Manufacturer
                        if (pdt_line.size() >= field_offsets[18])
                        {
                            int manu_last_pos = 0;
                            for (uint16_t last_pos = field_offsets[18]; last_pos < field_offsets[19] && last_pos < pdt_line.size(); last_pos++)
                                if (pdt_line[last_pos] != ' ')
                                    manu_last_pos = last_pos;
                            if (manu_last_pos != 0)
                            {
                                new_dcp->manufacturer = pdt_line.substr(field_offsets[18], manu_last_pos - field_offsets[18] + 1);
                                new_dcp->manufacturer.erase(std::remove_if(new_dcp->manufacturer.begin(), new_dcp->manufacturer.end(),
                                    [](char &c) {return !(*((uint8_t*)&c) < 128); }), new_dcp->manufacturer.end());
                            }
                        }

                        // Transmitter Model
                        if (pdt_line.size() >= field_offsets[19])
                        {
                            int model_last_pos = 0;
                            for (uint16_t last_pos = field_offsets[19]; last_pos < field_offsets[20] && last_pos < pdt_line.size(); last_pos++)
                                if (pdt_line[last_pos] != ' ')
                                    model_last_pos = last_pos;
                            if (model_last_pos != 0)
                            {
                                new_dcp->model = pdt_line.substr(field_offsets[19], model_last_pos - field_offsets[19] + 1);
                                new_dcp->model.erase(std::remove_if(new_dcp->model.begin(), new_dcp->model.end(),
                                    [](char &c) {return !(*((uint8_t*)&c) < 128); }), new_dcp->model.end());
                            }
                        }

                        //NMC Descriptor
                        if (pdt_line.size() >= field_offsets[22])
                        {
                            int nmc_last_pos = 0;
                            for (uint16_t last_pos = field_offsets[22]; last_pos < field_offsets[23] && last_pos < pdt_line.size(); last_pos++)
                                if (pdt_line[last_pos] != ' ')
                                    nmc_last_pos = last_pos;
                            if (nmc_last_pos != 0)
                            {
                                new_dcp->nmc_descriptor = pdt_line.substr(field_offsets[22], nmc_last_pos - field_offsets[22] + 1);
                                new_dcp->nmc_descriptor.erase(std::remove_if(new_dcp->nmc_descriptor.begin(), new_dcp->nmc_descriptor.end(),
                                    [](char &c) {return !(*((uint8_t*)&c) < 128); }), new_dcp->nmc_descriptor.end());
                            }
                        }

                        // SHEF Codes in this file are mostly wrong - ignore!

                        // Finish up
                        uint32_t device_address = std::stoul(pdt_line.substr(field_offsets[1], 8), nullptr, 16);
                        dcps[device_address] = new_dcp;
                    }
                    catch (std::exception &e)
                    {
                        if (bad_lines++ == 0)
                            first_error = e.what();
                    }
                }

                // One warning for the file, not one per line
                if (bad_lines > 0)
                    logger->warn("Skipped %zu PDT lines that could not be read (first error: %s)", bad_lines, first_error.c_str());
            }

            // Load PE info
            if (std::filesystem::exists(hads_path))
            {
                logger->info("Loading HADS data...");
                std::ifstream read_hads(hads_path);
                std::string hads_line;
                size_t bad_lines = 0;
                std::string first_error;
                std::vector<uint16_t> hads_offsets;
                hads_offsets.push_back(0);

                while (std::getline(read_hads, hads_line))
                {
                    std::stringstream hads_stream(hads_line);
                    std::string tmp;
                    std::vector<std::string> hads_tokens;
                    while (std::getline(hads_stream, tmp, '|'))
                    {
                        size_t first_letter = std::string::npos, last_letter = std::string::npos;
                        for (size_t i = 0; i < tmp.size(); i++)
                        {
                            if (first_letter == std::string::npos)
                            {
                                if (tmp[i] == ' ')
                                    continue;
                                first_letter = i;
                            }
                            if (tmp[i] != ' ')
                                last_letter = i;
                        }
                        if (first_letter == std::string::npos)
                            hads_tokens.push_back("");
                        else
                            hads_tokens.push_back(tmp.substr(first_letter, last_letter - first_letter + 1));
                    }

                    try
                    {
                        // Up to the description
                        if (hads_tokens.size() < 10)
                            throw std::runtime_error("too few fields");

                        uint32_t device_address = std::stoul(hads_tokens[0], nullptr, 16);

                        // The whole line is read before the DCP is changed or added
                        DCP hads_dcp;

                        // Latitude
                        std::stringstream degree_stream;
                        std::string degree_str;
                        degree_stream = std::stringstream(hads_tokens[5]);
                        std::getline(degree_stream, degree_str, ' ');
                        hads_dcp.lat = std::stof(degree_str);
                        std::getline(degree_stream, degree_str, ' ');
                        hads_dcp.lat += (std::stof(degree_str) / 60.0f) * (hads_dcp.lat > 0 ? 1 : -1);
                        std::getline(degree_stream, degree_str, ' ');
                        hads_dcp.lat += (std::stof(degree_str) / 3600.0f) * (hads_dcp.lat > 0 ? 1 : -1);

                        // Longitude
                        degree_stream = std::stringstream(hads_tokens[6]);
                        std::getline(degree_stream, degree_str, ' ');
                        hads_dcp.lon = std::stof(degree_str);
                        std::getline(degree_stream, degree_str, ' ');
                        hads_dcp.lon += (std::stof(degree_str) / 60.0f) * (hads_dcp.lon > 0 ? 1 : -1);
                        std::getline(degree_stream, degree_str, ' ');
                        hads_dcp.lon += (std::stof(degree_str) / 3600.0f) * (hads_dcp.lon > 0 ? 1 : -1);

                        for (size_t i = 11; i + 5 < hads_tokens.size(); i += 5)
                        {
                            if (hads_tokens[i] == "")
                                break;

                            PEInfo new_info;
                            new_info.record_interval = std::stoi(hads_tokens[i + 1]);
                            new_info.read_to_transmit_offset = std::stoi(hads_tokens[i + 2]);
                            new_info.base_elevation = std::stoi(hads_tokens[i + 3]);
                            new_info.correction = std::stoi(hads_tokens[i + 4]);

                            if (shef_codes.count(hads_tokens[i]) > 0)
                                new_info.name = shef_codes[hads_tokens[i]];
                            else
                                new_info.name = hads_tokens[i];

                            hads_dcp.pe_info.emplace_back(new_info);
                        }

                        std::shared_ptr<DCP> this_dcp;
                        if (dcps.count(device_address) > 0)
                            this_dcp = dcps[device_address];

                        // DADDs should have all DCPs... but they do not. Fill in extras HADS has
                        else
                        {
                            this_dcp = std::make_shared<DCP>();
                            this_dcp->agency = hads_tokens[2];
                            this_dcp->state = hads_tokens[3];

                            // Other info
                            this_dcp->transmit_interval = std::stoi(hads_tokens[8]);
                            dcps[device_address] = this_dcp;
                        }

                        this_dcp->lat = hads_dcp.lat;
                        this_dcp->lon = hads_dcp.lon;
                        this_dcp->description = hads_tokens[9];
                        this_dcp->pe_info.insert(this_dcp->pe_info.end(), hads_dcp.pe_info.begin(), hads_dcp.pe_info.end());
                    }
                    catch (std::exception &e)
                    {
                        if (bad_lines++ == 0)
                            first_error = e.what();
                    }
                }

                if (bad_lines > 0)
                    logger->warn("Skipped %zu HADS lines that could not be read (first error: %s)", bad_lines, first_error.c_str());
            }

            logger->info("Loaded %zu DCPs for DCS processing", dcps.size());
            return dcps;
        }

        bool GOESLRITDataDecoderModule::processDCS(uint8_t* data, size_t size)
        {
            DCSFile dcs_file;

            // The 64 byte header and the 4 byte file CRC
            if (size < 68)
            {
                logger->warn("Invalid DCS File size! Not parsing");
                return false;
            }

            // DCS Header
            dcs_file.name = std::string(&data[0], &data[32]);
            size_t file_size = std::stoull(std::string(&data[32], &data[40]));
            dcs_file.source = std::string(&data[40], &data[44]);
            dcs_file.type = std::string(&data[44], &data[48]);
            // dcs_file.exp_field = std::string(&data[48], &data[60]);
            dcs_file.header_crc_pass =
                (uint32_t)(data[63] << 24 | data[62] << 16 | data[61] << 8 | data[60]) == dcs_crc32.compute(data, 60);

            if (size != file_size)
            {
                logger->warn("Invalid DCS File size! Not parsing");
                return false;
            }

            dcs_file.file_crc_pass =
                (uint32_t)(data[size - 1] << 24 | data[size - 2] << 16 | data[size - 3] << 8 | data[size - 4]) == dcs_crc32.compute(data, size - 4);

            // Trim whitepace
            dcs_file.name.erase(dcs_file.name.find_last_not_of(" ") + 1);
            dcs_file.source.erase(dcs_file.source.find_last_not_of(" ") + 1);
            dcs_file.type.erase(dcs_file.type.find_last_not_of(" ") + 1);
            // dcs_file.exp_field.erase(dcs_file.exp_field.find_last_not_of(" ") + 1);

            // Loop through all blocks
            uint8_t* block_ptr = &data[64];
            while (block_ptr < &data[size - 4])
            {
                // Variables frequently re-used later
                uint16_t block_crc = 0xffff;
                std::stringstream hex_stream;

                // Get Block ID and size
                uint8_t block_id = block_ptr[0];
                size_t block_length = block_ptr[2] << 8 | block_ptr[1];

                // Sanity checks
                if (&block_ptr[block_length] > &data[size - 4])
                {
                    logger->warn("Invalid DCS block length! Skipping remainder of file");
                    return false;
                }
                if (block_length == 5)
                {
                    // Empty file, ignore
                    block_ptr += 5;
                    continue;
                }

                // ID, length and CRC (5 bytes), plus the 36 byte header of a DCP message or the 24 byte
                // header of a missed message (HRIT DCS File Format, Rev 1)
                size_t min_block_length = block_id == 1 ? 41 : block_id == 2 ? 29 : 5;
                if (block_length < min_block_length)
                {
                    logger->warn("Invalid DCS block length! Skipping remainder of file");
                    return false;
                }

                // Calculate Block CRC
                for (uint16_t i = 0; i < block_length - 2; i++)
                    block_crc = (block_crc << 8) ^ satdump::xrit::crc_table[(block_crc >> 8) ^ (uint16_t)block_ptr[i]];
                bool message_crc_pass = (uint16_t)(block_ptr[block_length - 1] << 8 | block_ptr[block_length - 2]) == block_crc;

                // DCP Message Processing
                if (block_id == 1)
                {
                    std::shared_ptr<DCSMessage> dcs_message = std::make_shared<DCSMessage>();
                    dcs_message->header.crc_pass = message_crc_pass;

                    // DCP Sequence Number
                    dcs_message->header.sequence_number = block_ptr[5] << 16 | block_ptr[4] << 8 | block_ptr[3];

                    // Message Flags: Data rate (Unknown, 100, 300, or 1200)
                    if ((block_ptr[6] & 0b111) == 0b001)
                        dcs_message->header.data_rate = "100";
                    else if ((block_ptr[6] & 0b111) == 0b010)
                        dcs_message->header.data_rate = "300";
                    else if ((block_ptr[6] & 0b111) == 0b011)
                        dcs_message->header.data_rate = "1200";
                    else if ((block_ptr[6] & 0b111) == 0b000)
                        dcs_message->header.data_rate = "Undefined";
                    else
                        dcs_message->header.data_rate = "Reserved";

                    // Other Message Flags
                    dcs_message->header.cs_platform = (block_ptr[6] & 0b1000) == 0b1000 ? "CS2" : "CS1";
                    dcs_message->header.parity_errors = (block_ptr[6] & 0b10000) == 0b10000;
                    dcs_message->header.no_eot = (block_ptr[6] & 0b100000) == 0b100000;
                    //Last 2 bits of block_ptr[6] are reserved (should be 0)

                    // Abnormal Received Message Flags
                    dcs_message->header.address_corrected = (block_ptr[7] & 0b1) == 0b1;
                    dcs_message->header.uncorrectable_address = (block_ptr[7] & 0b10) == 0b10;
                    dcs_message->header.invalid_address = (block_ptr[7] & 0b100) == 0b100;
                    dcs_message->header.pdt_incomplete = (block_ptr[7] & 0b1000) == 0b1000;
                    dcs_message->header.timing_error = (block_ptr[7] & 0b10000) == 0b10000;
                    dcs_message->header.unexpected_message = (block_ptr[7] & 0b100000) == 0b100000;
                    dcs_message->header.wrong_channel = (block_ptr[7] & 0b1000000) == 0b1000000;
                    //Last bit of block_ptr[6] is reserved (should be 0)

                    // Address (Hex)
                    hex_stream << std::hex << std::setfill('0')
                        << std::setw(2) << +block_ptr[11]
                        << std::setw(2) << +block_ptr[10]
                        << std::setw(2) << +block_ptr[9]
                        << std::setw(2) << +block_ptr[8];

                    // Address (int)
                    uint32_t address_int = (uint32_t)block_ptr[11] << 24 | (uint32_t)block_ptr[10] << 16 |
                        (uint32_t)block_ptr[9] << 8 | (uint32_t)block_ptr[8];

                    // Skip if we're filtering messages
                    if (filtered_dcps.size() > 0 && filtered_dcps.count(address_int) == 0)
                    {
                        block_ptr += block_length;
                        continue;
                    }

                    // Pull in the DCP, if available
                    dcp_mtx.lock();
                    if (dcp_list.count(address_int) > 0)
                        dcs_message->dcp = dcp_list[address_int];
                    dcp_mtx.unlock();

                    dcs_message->header.corrected_address = hex_stream.str();
                    hex_stream.str(""); // clear() alone only resets the error flags
                    hex_stream.clear();

                    //Start time, end time, and signal strength
                    dcs_message->header.carrier_start = bcdDateToString(&block_ptr[12]);
                    dcs_message->header.message_end = bcdDateToString(&block_ptr[19]);
                    dcs_message->header.signal_strength = ((block_ptr[27] << 8 | block_ptr[26]) & 0x03ff) / 10.0f; // First 6 bits reserved

                    // Frequency offset. First 2 bits reserved; signed!
                    uint16_t masked_freq_offset_10x = (block_ptr[29] << 8 | block_ptr[28]) & 0x3fff;
                    dcs_message->header.freq_offset = (float)((int)((masked_freq_offset_10x ^ 0x2000) - 0x2000)) / 10.0f;

                    // Phase noise (last 12 bits) and modulation index (first 2 bits). Bits 3-4 reserved
                    dcs_message->header.phase_noise = ((block_ptr[31] << 8 | block_ptr[30]) & 0x0fff) / 100.0f;
                    if ((block_ptr[31] >> 6) == 0b00)
                        dcs_message->header.modulation_index = "Unknown";
                    else if ((block_ptr[31] >> 6) == 0b01)
                        dcs_message->header.modulation_index = "Normal";
                    else if ((block_ptr[31] >> 6) == 0b10)
                        dcs_message->header.modulation_index = "High";
                    else if ((block_ptr[31] >> 6) == 0b11)
                        dcs_message->header.modulation_index = "Low";

                    // Good phase
                    dcs_message->header.good_phase = block_ptr[32] / 2.0f;

                    // Spacecraft ID (first 4 bits) and Channel (last 10 bits). Bits 5-6 reserved
                    dcs_message->header.channel = (block_ptr[34] << 8 | block_ptr[33]) & 0x03ff;
                    if ((block_ptr[34] >> 4) == 0b0000)
                        dcs_message->header.spacecraft = "Unknown";
                    else if ((block_ptr[34] >> 4) == 0b0001)
                        dcs_message->header.spacecraft = "GOES-East";
                    else if ((block_ptr[34] >> 4) == 0b0010)
                        dcs_message->header.spacecraft = "GOES-West";
                    else if ((block_ptr[34] >> 4) == 0b0011)
                        dcs_message->header.spacecraft = "GOES-Central";
                    else if ((block_ptr[34] >> 4) == 0b0100)
                        dcs_message->header.spacecraft = "GOES-Test";
                    else
                        dcs_message->header.spacecraft = "Reserved";

                    // Source ID
                    std::string source_id = std::string(&block_ptr[35], &block_ptr[37]);
                    if (source_id == "UP")
                        dcs_message->header.drgs_source = "NOAA WCDA E/W Prime - Wallops Island, VA";
                    else if (source_id == "UB")
                        dcs_message->header.drgs_source = "NOAA WCDA E/W Backup - Wallops Island, VA";
                    else if (source_id == "NP")
                        dcs_message->header.drgs_source = "NOAA NSOF E/W Prime - Suitland, MD";
                    else if (source_id == "NB")
                        dcs_message->header.drgs_source = "NOAA NSOF E/W Backup - Suitland, MD";
                    else if (source_id == "XE")
                        dcs_message->header.drgs_source = "USGS EDDN East - EROS, Sioux Falls, SD";
                    else if (source_id == "XW")
                        dcs_message->header.drgs_source = "USGS EDDN West - EROS, Sioux Falls, SD";
                    else if (source_id == "RE")
                        dcs_message->header.drgs_source = "USACE MVR East - Rock Island, IL";
                    else if (source_id == "RW")
                        dcs_message->header.drgs_source = "USACE MVR West - Rock Island, IL";
                    else if (source_id == "d1")
                        dcs_message->header.drgs_source = "NIFC Unit 1 West - Boise, ID";
                    else if (source_id == "d2")
                        dcs_message->header.drgs_source = "NIFC Unit 2 West - Boise, ID";
                    else if (source_id == "LE")
                        dcs_message->header.drgs_source = "USACE LRD East - Cincinnati, OH";
                    else if (source_id == "SF")
                        dcs_message->header.drgs_source = "SFWMD East - Palm Beach, FL";
                    else if (source_id == "OW")
                        dcs_message->header.drgs_source = "USACE NOW - Omaha, NE";
                    else
                        dcs_message->header.drgs_source = "Unknown - " + printableOrHex(&block_ptr[35], 2);

                    //std::string source_secondary = std::string(&block_ptr[37], &block_ptr[39]);

                    // The first data byte, if the message has data
                    if (block_length > 41)
                    {
                        dcs_message->header.type_id = block_ptr[39] & 0x3f;
                        hex_stream << std::hex << std::setfill('0') << std::setw(2) << +block_ptr[39];
                    }

                    // Initial body parsing
                    bool found_beginning = false;
                    for (size_t i = 40; i < block_length - 2; i++)
                    {
                        // Save raw data as hex
                        hex_stream << std::setw(2) << +block_ptr[i];

                        // Modified ascii to ascii
                        if (!found_beginning && block_ptr[i] == 0x20)
                            continue;
                        found_beginning = true;
                        dcs_message->data_ascii += block_ptr[i] & 0x7F;
                    }

                    dcs_message->data_raw = hex_stream.str();
                    hex_stream.str("");
                    hex_stream.clear();

                    // Parse known message types
                    if (dcs_message->data_ascii.empty())
                    {
                        // Do nothing
                    }

                    // PRS Messages - modified SHEF
                    else if (dcs_message->data_ascii.substr(0, 4) == ":PRS" && dcs_message->data_ascii.size() > 3)
                    {
                        // Ignore for now...
                    }

                    // SHEF
                    else if (dcs_message->data_ascii[0] == ':' && dcs_message->data_ascii.size() > 1)
                    {
                        std::stringstream message_stream(dcs_message->data_ascii);
                        std::string instrument_string;
                        while (std::getline(message_stream, instrument_string, ':'))
                        {
                            if (instrument_string.empty())
                                continue;

                            std::stringstream value_stream(instrument_string);
                            std::vector<std::string> value_strings;
                            std::string tmp_value;
                            while (std::getline(value_stream, tmp_value, ' '))
                            {
                                if (tmp_value.empty())
                                    continue;

                                bool is_number = true;
                                if (value_strings.size() == 1 && value_stream.peek() != EOF)
                                {
                                    for (size_t i = 0; i < tmp_value.size(); i++)
                                    {
                                        if (!((tmp_value[i] >= '0' && tmp_value[i] <= '9') ||
                                            (tmp_value.size() > 1 && (tmp_value[i] == '-' || tmp_value[i] == '.'))))
                                        {
                                            is_number = false;
                                            break;
                                        }
                                    }
                                }

                                if (is_number)
                                    value_strings.push_back(tmp_value);
                                else
                                    value_strings[0] += " " + tmp_value;
                            }

                            if (value_strings.size() == 0)
                                continue;

                            DCSValue new_value;
                            std::string sensor_label = value_strings[0];
                            std::string sensor_suffix;
                            if (sensor_label.size() == 3 && sensor_label[0] >= 'A' && sensor_label[0] <= 'Z' &&
                                sensor_label[1] >= 'A' && sensor_label[1] <= 'Z' &&
                                sensor_label[2] >= '0' && sensor_label[2] <= '9')
                            {
                                sensor_suffix = " #";
                                sensor_suffix.push_back(sensor_label[2]);
                                sensor_label = sensor_label.substr(0, sensor_label.size() - 1);
                            }

                            if (shef_codes.count(sensor_label) > 0)
                                new_value.name = shef_codes[sensor_label] + sensor_suffix;
                            else
                                new_value.name = value_strings[0];

                            // Header with no body
                            if (value_strings.size() < 2)
                                continue;

                            // Simple header/value
                            else if (value_strings.size() == 2)
                                new_value.values.push_back(value_strings[1]);

                            // Standard value
                            else
                            {
                                size_t val_offset = 2;
                                try
                                {
                                    new_value.reading_age = std::stoi(value_strings[1]);
                                    if (value_strings[2][0] == '#' && value_strings[2].size() > 1)
                                    {
                                        val_offset++;
                                        new_value.interval = std::stoi(value_strings[2].substr(1, value_strings[2].size() - 1));
                                    }
                                }
                                catch (std::exception &)
                                {
                                    continue;
                                }

                                while (val_offset < value_strings.size())
                                    new_value.values.push_back(value_strings[val_offset++]);
                            }

                            dcs_message->data_values.emplace_back(new_value);
                        }

                        if (dcs_message->data_values.size() > 0)
                            dcs_message->data_type = "SHEF";
                    }

                    // Pseudobinary B
                    else if (dcs_message->data_ascii[0] == 'B' && (dcs_message->data_ascii[1] == '1' ||
                        dcs_message->data_ascii[1] == '2' || dcs_message->data_ascii[1] == '3' ||
                        dcs_message->data_ascii[1] == '4' || dcs_message->data_ascii[1] == 'C')
                        && dcs_message->data_ascii.size() > 4)
                    {
                        // Pseudobinary B and D can only be decoded if we know what data to expect.
                        // 
                        // - Type D is not used on platforms listed in HADS as of November 2024,
                        //   so no point in decoding it here.
                        // - BS* seems to be similar to BC*, but the values are interleaved. We'd
                        //   need to know how many of each to expect, which we don't. So, no
                        //   decoding for BS* Pseudobinary files unfortunately!

                        if (dcs_message->dcp != nullptr && dcs_message->dcp->pe_info.size() > 0)
                        {
                            size_t num_physical_elements = dcs_message->dcp->pe_info.size();
                            if (dcs_message->data_ascii[1] == 'C' && dcs_message->dcp->pe_info.back().name == "Voltage - battery (volt)")
                                num_physical_elements--;

                            int data_bytes = dcs_message->data_ascii.size() - 4;
                            size_t data_end = dcs_message->data_ascii.find_first_of(' ');
                            if (data_end != std::string::npos)
                                data_bytes -= dcs_message->data_ascii.size() - data_end;

                            // No element left to read (a BC message from a DCP that only lists the battery voltage),
                            // or no data before the first space: nothing to decode
                            if (num_physical_elements > 0 && data_bytes > 0 && data_bytes % (num_physical_elements * 3) == 0)
                            {
                                dcs_message->data_type = "Pseudobinary B";
                                int sensor_offset = 3;

                                std::string pseudo_string = dcs_message->data_ascii;
                                std::replace(pseudo_string.begin(), pseudo_string.end(), '?', (char)0x7f); //Del

                                for (size_t pe_count = 0; pe_count < num_physical_elements; pe_count++)
                                {
                                    DCSValue new_value;
                                    new_value.reading_age = pseudo_string[2] - 0x40;
                                    new_value.name = dcs_message->dcp->pe_info[pe_count].name;
                                    new_value.interval = dcs_message->dcp->pe_info[pe_count].record_interval;
                                    for (size_t i = 0; i < data_bytes / num_physical_elements / 3; i++)
                                    {
                                        // No reading
                                        if (pseudo_string.substr(sensor_offset + (3 * i), 3) == "///")
                                        {
                                            new_value.values.emplace_back("0");
                                            continue;
                                        }

                                        uint32_t val_int = (uint32_t)(pseudo_string[sensor_offset + (3 * i) + 2] - 0x40) |
                                            ((uint32_t)(pseudo_string[sensor_offset + (3 * i) + 1] - 0x40) << 6) |
                                            ((uint32_t)(pseudo_string[sensor_offset + (3 * i)] - 0x40) << 12);

                                        new_value.values.emplace_back(std::to_string((float)((int)((val_int ^ 0x20000) - 0x20000)) / 100.0f));
                                    }

                                    sensor_offset += data_bytes / num_physical_elements;
                                    dcs_message->data_values.emplace_back(new_value);
                                }

                                // Get Battery Value
                                if (dcs_message->data_ascii[1] != 'C')
                                {
                                    DCSValue battery_value;
                                    battery_value.reading_age = dcs_message->data_ascii[2] - 0x40;
                                    battery_value.name = "Voltage - battery (volt)";
                                    battery_value.values.emplace_back(std::to_string((float)(dcs_message->data_ascii[sensor_offset] - 0x40) * 0.234 + 10.6));
                                    dcs_message->data_values.emplace_back(battery_value);
                                }

                                // BC Battery value - reverse engineered equation. Seems good with wide range of sample values
                                else if (dcs_message->dcp->pe_info.back().name == "Voltage - battery (volt)")
                                {
                                    DCSValue battery_value;
                                    battery_value.reading_age = dcs_message->data_ascii[2] - 0x40;
                                    battery_value.name = "Voltage - battery (volt)";
                                    battery_value.values.emplace_back(std::to_string((float)(dcs_message->data_ascii[sensor_offset] - 0x40) * 0.313 + 0.285));
                                    dcs_message->data_values.emplace_back(battery_value);
                                }
                            }
                        }
                    }

                    // Pseudobinary C
                    // Rarely used, but only pseudobinary format that
                    // can be accurately decoded without DCP info
                    else if (dcs_message->data_ascii[0] == 'C' && (dcs_message->data_ascii[1] == '1' ||
                        dcs_message->data_ascii[1] == '2' || dcs_message->data_ascii[1] == '3' ||
                        dcs_message->data_ascii[1] == '4') && dcs_message->data_ascii[2] == '+' && dcs_message->data_ascii.size() > 13)
                    {
                        size_t end_of_data = dcs_message->data_ascii.find_last_of('.');
                        if (end_of_data != std::string::npos)
                        {
                            dcs_message->data_type = "Pseudobinary C";

                            std::string pseudo_string = dcs_message->data_ascii.substr(3, end_of_data - 3);
                            std::replace(pseudo_string.begin(), pseudo_string.end(), '?', (char)0x7f); //Del

                            std::stringstream message_stream(pseudo_string);
                            std::string instrument_string;
                            while (std::getline(message_stream, instrument_string, '+'))
                            {
                                // Sensor, day of year, minute of day and interval
                                if (instrument_string.size() < 7)
                                    continue;

                                DCSValue new_value;
                                new_value.name = "Sensor " + std::to_string((int)(instrument_string[0] - 0x40));

                                // Skipping Day of year

                                // Minute of day to compute reading age
                                uint16_t recorded_minute = ((uint32_t)(instrument_string[3] - 0x40) << 6) | (instrument_string[4] - 0x40);
                                uint16_t transmission_minute = ((block_ptr[16] & 0x0f) * 10 + ((block_ptr[15] & 0xf0) >> 4)) * 60 +
                                    (block_ptr[15] & 0x0f) * 10 + ((block_ptr[14] & 0xf0) >> 4);
                                new_value.reading_age = transmission_minute - recorded_minute;

                                // Interval
                                new_value.interval = ((uint32_t)(instrument_string[5] - 0x40) << 6) | (instrument_string[6] - 0x40);

                                // Reading values
                                for (size_t i = 7; i + 2 < instrument_string.size(); i += 3)
                                {
                                    // No reading
                                    if (instrument_string.substr(i, 3) == "///")
                                    {
                                        new_value.values.emplace_back("0");
                                        continue;
                                    }

                                    uint32_t val_int = (uint32_t)(instrument_string[i + 2] - 0x40) |
                                        ((uint32_t)(instrument_string[i + 1] - 0x40) << 6) |
                                        ((uint32_t)(instrument_string[i] - 0x40) << 12);

                                    new_value.values.emplace_back(std::to_string((float)((int)((val_int ^ 0x20000) - 0x20000)) / 100.0f));
                                }

                                dcs_message->data_values.emplace_back(new_value);
                            }

                            if (dcs_message->dcp != nullptr)
                            {
                                size_t i = 0;
                                for (PEInfo &pe_info : dcs_message->dcp->pe_info)
                                {
                                    if (i >= dcs_message->data_values.size())
                                        break;
                                    dcs_message->data_values[i].name = pe_info.name;
                                    i++;
                                }
                            }

                            // Get Battery Value
                            if (end_of_data < dcs_message->data_ascii.size() - 1)
                            {
                                DCSValue battery_value;
                                battery_value.name = "Voltage - battery (volt)";
                                battery_value.values.emplace_back(std::to_string((float)(dcs_message->data_ascii[end_of_data + 1] - 0x40) * 0.234 + 10.6));
                                dcs_message->data_values.emplace_back(battery_value);
                            }
                        }
                    }

                    // Pseudobinary 2 (B Random)
                    else if (dcs_message->data_ascii[0] == '2' && dcs_message->data_ascii.size() > 7 && (dcs_message->data_ascii.size() - 5) % 3 == 0)
                    {
                        int data_bytes = dcs_message->data_ascii.size() - 5;
                        if (dcs_message->dcp != nullptr && dcs_message->dcp->pe_info.size() > 0 && data_bytes / dcs_message->dcp->pe_info.size() / 3 > 0 &&
                            data_bytes % (dcs_message->dcp->pe_info.size() * 3) == 0)
                        {
                            dcs_message->data_type = "Pseudobinary 2";
                            int sensor_offset = 2;

                            std::string pseudo_string = dcs_message->data_ascii;
                            std::replace(pseudo_string.begin(), pseudo_string.end(), '?', (char)0x7f); //Del

                            for (size_t pe_count = 0; pe_count < dcs_message->dcp->pe_info.size(); pe_count++)
                            {
                                DCSValue new_value;
                                new_value.reading_age = pseudo_string[1] - 0x40;
                                new_value.name = dcs_message->dcp->pe_info[pe_count].name;
                                new_value.interval = dcs_message->dcp->pe_info[pe_count].record_interval;
                                for (size_t i = 0; i < data_bytes / dcs_message->dcp->pe_info.size() / 3; i++)
                                {
                                    // No reading
                                    if (pseudo_string.substr(sensor_offset + (3 * i), 3) == "///")
                                    {
                                        new_value.values.emplace_back("0");
                                        continue;
                                    }

                                    uint32_t val_int = (uint32_t)(pseudo_string[sensor_offset + (3 * i) + 2] - 0x40) |
                                        ((uint32_t)(pseudo_string[sensor_offset + (3 * i) + 1] - 0x40) << 6) |
                                        ((uint32_t)(pseudo_string[sensor_offset + (3 * i)] - 0x40) << 12);

                                    new_value.values.emplace_back(std::to_string((float)((int)((val_int ^ 0x20000) - 0x20000)) / 100.0f));
                                }

                                sensor_offset += data_bytes / dcs_message->dcp->pe_info.size();
                                dcs_message->data_values.emplace_back(new_value);
                            }

                            // Transmission count
                            {
                                DCSValue transmission_count;
                                transmission_count.name = "Transmissions since reboot";
                                transmission_count.values.emplace_back(std::to_string((uint16_t)((uint32_t)(dcs_message->data_ascii[sensor_offset] - 0x40) << 6 |
                                    (dcs_message->data_ascii[sensor_offset + 1] - 0x40))));
                                dcs_message->data_values.emplace_back(transmission_count);
                            }

                            // Get Battery Value
                            {
                                DCSValue battery_value;
                                battery_value.name = "Voltage - battery (volt)";
                                battery_value.values.emplace_back(std::to_string((float)(dcs_message->data_ascii[sensor_offset + 2] - 0x40) * 0.234 + 10.6));
                                dcs_message->data_values.emplace_back(battery_value);
                            }
                        }
                    }

                    // ASCII Files
                    else if (dcs_message->data_ascii.substr(0, 2) == "\r\n")
                    {
                        dcs_message->data_type = "ASCII";

                        // Check for column/row data - requires dcp info!
                        if (dcs_message->dcp != nullptr && dcs_message->dcp->pe_info.size() > 0 &&
                            dcs_message->data_ascii.find_first_not_of("0123456789-. \r\n") == std::string::npos)
                        {
                            std::vector<std::vector<std::string>> column_matrix;
                            std::string filtered_ascii_data = dcs_message->data_ascii;
                            filtered_ascii_data.erase(std::remove(filtered_ascii_data.begin(), filtered_ascii_data.end(), '\r'), filtered_ascii_data.end());
                            std::stringstream ascii_linestream(filtered_ascii_data);
                            std::string ascii_line;

                            while (std::getline(ascii_linestream, ascii_line))
                            {
                                if (ascii_line.empty())
                                    continue;

                                column_matrix.emplace_back(std::vector<std::string>());
                                std::stringstream value_stream(ascii_line);
                                std::string value_string;

                                while (std::getline(value_stream, value_string, ' '))
                                {
                                    if (value_string.empty())
                                        continue;

                                    column_matrix.back().emplace_back(value_string);
                                }
                            }

                            // Values are each on their own line
                            if (column_matrix.size() == dcs_message->dcp->pe_info.size())
                            {
                                dcs_message->data_type = "ASCII Rows";

                                for (size_t i = 0; i < column_matrix.size(); i++)
                                {
                                    DCSValue new_value;
                                    new_value.name = dcs_message->dcp->pe_info[i].name;
                                    for (size_t j = 0; j < column_matrix[i].size(); j++)
                                        new_value.values.push_back(column_matrix[i][j]);

                                    dcs_message->data_values.emplace_back(new_value);
                                }
                            }

                            // Values are in their own column, with the occasional exception of battery
                            else if (column_matrix.size() > 0 && (column_matrix[0].size() == dcs_message->dcp->pe_info.size() ||
                                (column_matrix.back().size() == dcs_message->dcp->pe_info.size() &&
                                    column_matrix[0].size() == column_matrix.back().size() - 1)))
                            {
                                dcs_message->data_type = "ASCII Columns";

                                for (size_t i = 0; i < column_matrix[0].size(); i++)
                                {
                                    DCSValue new_value;
                                    new_value.name = dcs_message->dcp->pe_info[i].name;
                                    for (size_t j = 0; j < column_matrix.size(); j++)
                                        if (i < column_matrix[j].size())
                                            new_value.values.push_back(column_matrix[j][i]);

                                    dcs_message->data_values.emplace_back(new_value);
                                }

                                if (column_matrix[0].size() == column_matrix.back().size() - 1)
                                {
                                    DCSValue trailing_value;
                                    trailing_value.name = dcs_message->dcp->pe_info.back().name;
                                    trailing_value.values.push_back(column_matrix.back().back());
                                    dcs_message->data_values.emplace_back(trailing_value);
                                }
                            }
                        }
                    }

                    dcs_file.blocks.push_back(dcs_message);
                    if (is_gui)
                    {
                        ui_dcs_mtx.lock();
                        ui_dcs_messages.push_front(dcs_message);
                        ui_dcs_mtx.unlock();
                    }
                }

                // Missed Message Processing
                else if (block_id == 2)
                {
                    std::shared_ptr<MissedMessage> missed_message = std::make_shared<MissedMessage>();
                    missed_message->header.crc_pass = message_crc_pass;

                    // DCP Sequence Number
                    missed_message->header.sequence_number = block_ptr[5] << 16 | block_ptr[4] << 8 | block_ptr[3];

                    // Message Flags: Data rate (Unknown, 100, 300, or 1200)
                    // First 5 bits not used
                    if ((block_ptr[6] & 0b111) == 0b001)
                        missed_message->header.data_rate = "100";
                    else if ((block_ptr[6] & 0b111) == 0b010)
                        missed_message->header.data_rate = "300";
                    else if ((block_ptr[6] & 0b111) == 0b011)
                        missed_message->header.data_rate = "1200";
                    else if ((block_ptr[6] & 0b111) == 0b000)
                        missed_message->header.data_rate = "Undefined";
                    else
                        missed_message->header.data_rate = "Reserved";

                    // Address (Hex)
                    hex_stream << std::hex << std::setfill('0')
                        << std::setw(2) << +block_ptr[10]
                        << std::setw(2) << +block_ptr[9]
                        << std::setw(2) << +block_ptr[8]
                        << std::setw(2) << +block_ptr[7];

                    // Address (int)
                    uint32_t address_int = (uint32_t)block_ptr[10] << 24 | (uint32_t)block_ptr[9] << 16 |
                        (uint32_t)block_ptr[8] << 8 | (uint32_t)block_ptr[7];

                    // Skip if we're filtering messages
                    if (filtered_dcps.size() > 0 && filtered_dcps.count(address_int) == 0)
                    {
                        block_ptr += block_length;
                        continue;
                    }

                    // Pull in DCP, if available
                    dcp_mtx.lock();
                    if (dcp_list.count(address_int) > 0)
                        missed_message->dcp = dcp_list[address_int];
                    dcp_mtx.unlock();

                    missed_message->header.platform_address = hex_stream.str();
                    hex_stream.str("");
                    hex_stream.clear();

                    // Window start and end
                    missed_message->header.window_start = bcdDateToString(&block_ptr[11]);
                    missed_message->header.window_end = bcdDateToString(&block_ptr[18]);

                    // Spacecraft ID (first 4 bits) and Channel (last 10 bits). Bits 5-6 reserved
                    missed_message->header.channel = (block_ptr[26] << 8 | block_ptr[25]) & 0x03ff;
                    if ((block_ptr[26] >> 4) == 0b0000)
                        missed_message->header.spacecraft = "Unknown";
                    else if ((block_ptr[26] >> 4) == 0b0001)
                        missed_message->header.spacecraft = "GOES-East";
                    else if ((block_ptr[26] >> 4) == 0b0010)
                        missed_message->header.spacecraft = "GOES-West";
                    else if ((block_ptr[26] >> 4) == 0b0011)
                        missed_message->header.spacecraft = "GOES-Central";
                    else if ((block_ptr[26] >> 4) == 0b0100)
                        missed_message->header.spacecraft = "GOES-Test";
                    else
                        missed_message->header.spacecraft = "Reserved";

                    dcs_file.blocks.emplace_back(missed_message);
                }

                // Unknown block
                else
                    logger->warn("Unknown Block ID %hu, skipping", block_id);

                block_ptr += block_length;
            }

            // Write out data
            // Do not save if filtering and all blocks are filtered out
            if (filtered_dcps.empty() || dcs_file.blocks.size() > 0)
            {
                // The name comes from the received header: a damaged one must not write outside
                // DCS/, and files without a name must not overwrite each other
                std::string file_name = safeDCSFileName(dcs_file.name);
                if (file_name.empty())
                {
                    int n = 1;
                    do
                        file_name = "unnamed_" + std::to_string(n++);
                    while (std::filesystem::exists(directory + "/DCS/" + file_name + ".json"));
                }
                std::string path = directory + "/DCS/" + file_name + ".json";

                logger->info("Writing file %s...", path.c_str());
                nlohmann::ordered_json export_json = dcs_file;
                // The file name, source and type are bytes of the file header: one that is not
                // UTF-8 must not lose the whole file. Dumped before the file is opened, so
                // that a failure does not leave it empty.
                std::string json_text = export_json.dump(4, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
                std::ofstream json_writer(path);
                if (!json_writer)
                    throw std::runtime_error("cannot open " + path + ": " + strerror(errno));
                json_writer << json_text;
                json_writer.close();
                if (!json_writer)
                    throw std::runtime_error("cannot write " + path + ": " + strerror(errno));
            }

            // Remove old messages from UI
            if (is_gui)
            {
                ui_dcs_mtx.lock();
                while (ui_dcs_messages.size() > 1000)
                    ui_dcs_messages.pop_back();
                ui_dcs_mtx.unlock();
            }

            return true;
        }

        void GOESLRITDataDecoderModule::drawDCSUI()
        {
            is_gui = true;
            ImGui::SetNextWindowSize(ImVec2(600 * ui_scale, 300 * ui_scale), ImGuiCond_Appearing);
            if (ImGui::Begin("DCS Viewer"))
            {
                ImGui::BeginTabBar("##dcsmessagestabbar");
                if (ImGui::BeginTabItem("Parsed Values"))
                {
                    ImGui::TextColored(style::theme.yellow, "%s", "Note:");
                    ImGui::SameLine();
                    ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
                    ImGui::TextUnformatted("Due to the variability of data on DCS, this decoder can only make a \"best effort\" attempt to decode data. Validate data before use.");
                    ImGui::PopTextWrapPos();

                    ImGui::BeginTable("##dcsparsedtable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit);
                    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_NoResize, 20 * ui_scale);
                    ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_NoResize, 75 * ui_scale);
                    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_NoResize, 200 * ui_scale);
                    ImGui::TableSetupColumn("Lat", ImGuiTableColumnFlags_NoResize, 50 * ui_scale);
                    ImGui::TableSetupColumn("Lon", ImGuiTableColumnFlags_NoResize, 50 * ui_scale);
                    ImGui::TableSetupColumn("Sensor Values", ImGuiTableColumnFlags_None, -1);
                    ImGui::TableHeadersRow();

                    ui_dcs_mtx.lock();
                    for (size_t i = 0; i < ui_dcs_messages.size(); i++)
                    {
                        if (ui_dcs_messages[i]->data_values.size() == 0)
                            continue;

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        if (ImGui::Button(std::string("+##" + std::to_string(i)).c_str()))
                            focused_dcs_message = ui_dcs_messages[i];
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextColored(style::theme.lavender, "%s", ui_dcs_messages[i]->header.corrected_address.c_str());

                        if (ui_dcs_messages[i]->dcp != nullptr)
                        {
                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextColored(style::theme.yellow, "%s", ui_dcs_messages[i]->dcp->description.c_str());
                            ImGui::SetItemTooltip("%s", ui_dcs_messages[i]->dcp->description.c_str());
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextColored(style::theme.green, "%.2f", ui_dcs_messages[i]->dcp->lat);
                            ImGui::TableSetColumnIndex(4);
                            ImGui::TextColored(style::theme.green, "%.2f", ui_dcs_messages[i]->dcp->lon);
                        }

                        ImGui::TableSetColumnIndex(5);
                        for (DCSValue& val : ui_dcs_messages[i]->data_values)
                        {
                            ImGui::BulletText("%s:", val.name.c_str());
                            for (std::string& val_record : val.values)
                            {
                                ImGui::SameLine();
                                ImGui::TextDisabled("%s", val_record.c_str());
                            }

                        }
                    }

                    ui_dcs_mtx.unlock();
                    ImGui::EndTable();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Other ASCII"))
                {
                    ImGui::BeginTable("##dcsasciitable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit);
                    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_NoResize, 20 * ui_scale);
                    ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_NoResize, 75 * ui_scale);
                    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_NoResize, 200 * ui_scale);
                    ImGui::TableSetupColumn("Lat", ImGuiTableColumnFlags_NoResize, 50 * ui_scale);
                    ImGui::TableSetupColumn("Lon", ImGuiTableColumnFlags_NoResize, 50 * ui_scale);
                    ImGui::TableSetupColumn("ASCII Data", ImGuiTableColumnFlags_None, -1);
                    ImGui::TableHeadersRow();

                    ui_dcs_mtx.lock();
                    for (size_t i = 0; i < ui_dcs_messages.size(); i++)
                    {
                        if (ui_dcs_messages[i]->data_type != "ASCII")
                            continue;

                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        if (ImGui::Button(std::string("+##" + std::to_string(i)).c_str()))
                            focused_dcs_message = ui_dcs_messages[i];
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextColored(style::theme.lavender, "%s", ui_dcs_messages[i]->header.corrected_address.c_str());

                        if (ui_dcs_messages[i]->dcp != nullptr)
                        {
                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextColored(style::theme.yellow, "%s", ui_dcs_messages[i]->dcp->description.c_str());
                            ImGui::SetItemTooltip("%s", ui_dcs_messages[i]->dcp->description.c_str());
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextColored(style::theme.green, "%.2f", ui_dcs_messages[i]->dcp->lat);
                            ImGui::TableSetColumnIndex(4);
                            ImGui::TextColored(style::theme.green, "%.2f", ui_dcs_messages[i]->dcp->lon);
                        }

                        ImGui::TableSetColumnIndex(5);
                        ImGui::TextUnformatted(ui_dcs_messages[i]->data_ascii.c_str() + 2);
                    }

                    ui_dcs_mtx.unlock();
                    ImGui::EndTable();
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("All Messages"))
                {
                    float wrap_pos = ImGui::GetContentRegionMax().x;
                    ImGui::BeginTable("##dcsmessagetable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit);
                    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_NoResize, 20 * ui_scale);
                    ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_NoResize, 75 * ui_scale);
                    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_NoResize, 200 * ui_scale);
                    ImGui::TableSetupColumn("Lat", ImGuiTableColumnFlags_NoResize, 50 * ui_scale);
                    ImGui::TableSetupColumn("Lon", ImGuiTableColumnFlags_NoResize, 50 * ui_scale);
                    ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_None, -1);
                    ImGui::TableHeadersRow();

                    ui_dcs_mtx.lock();
                    for (size_t i = 0; i < ui_dcs_messages.size(); i++)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        if (ImGui::Button(std::string("+##" + std::to_string(i)).c_str()))
                            focused_dcs_message = ui_dcs_messages[i];
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextColored(style::theme.lavender, "%s", ui_dcs_messages[i]->header.corrected_address.c_str());

                        if (ui_dcs_messages[i]->dcp != nullptr)
                        {
                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextColored(style::theme.yellow, "%s", ui_dcs_messages[i]->dcp->description.c_str());
                            ImGui::SetItemTooltip("%s", ui_dcs_messages[i]->dcp->description.c_str());
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextColored(style::theme.green, "%.2f", ui_dcs_messages[i]->dcp->lat);
                            ImGui::TableSetColumnIndex(4);
                            ImGui::TextColored(style::theme.green, "%.2f", ui_dcs_messages[i]->dcp->lon);
                        }

                        ImGui::TableSetColumnIndex(5);
                        ImGui::PushTextWrapPos(wrap_pos);
                        ImGui::TextUnformatted(ui_dcs_messages[i]->data_ascii.c_str());
                        ImGui::PopTextWrapPos();
                    }

                    ui_dcs_mtx.unlock();
                    ImGui::EndTable();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            ImGui::End();

            if (focused_dcs_message != nullptr)
            {
                bool keep_open = true;
                ImGui::SetNextWindowSize(ImVec2(0.0f, ImGui::GetMainViewport()->Size.y / 2.0), ImGuiCond_Appearing);
                if (ImGui::Begin("DCS Message Details", &keep_open))
                {
                    float wrap_pos = ImGui::GetContentRegionMax().x;

                    ImGui::SeparatorText("Header");
                    ImGui::BulletText("Address");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.corrected_address.c_str());
                    ImGui::BulletText("Channel");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%hu", focused_dcs_message->header.channel);
                    ImGui::BulletText("Data Rate");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.data_rate.c_str());
                    ImGui::BulletText("Sequence Number");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%u", focused_dcs_message->header.sequence_number);
                    ImGui::BulletText("CS Platform");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.cs_platform.c_str());
                    ImGui::BulletText("DRGS Source");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.drgs_source.c_str());
                    ImGui::BulletText("Receiving Spacecraft");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.spacecraft.c_str());
                    ImGui::BulletText("Carrier Start");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.carrier_start.c_str());
                    ImGui::BulletText("Message End");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.message_end.c_str());
                    ImGui::BulletText("Message Type ID");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%d", focused_dcs_message->header.type_id);
                    ImGui::BulletText("Frequency Offset");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%.2f", focused_dcs_message->header.freq_offset);
                    ImGui::BulletText("Good Phase");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%.2f", focused_dcs_message->header.good_phase);
                    ImGui::BulletText("Phase Noise");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%.2f", focused_dcs_message->header.phase_noise);
                    ImGui::BulletText("Signal Strength");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%.2f", focused_dcs_message->header.signal_strength);
                    ImGui::BulletText("Modulation Index");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.modulation_index.c_str());
                    ImGui::BulletText("Address Corrected");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.address_corrected ? "Yes" : "No");
                    ImGui::BulletText("Invalid Address");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.invalid_address ? "Yes" : "No");
                    ImGui::BulletText("Uncorrectable Address");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.uncorrectable_address ? "Yes" : "No");
                    ImGui::BulletText("CRC Pass");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.crc_pass ? "Yes" : "No");
                    ImGui::BulletText("No EOT");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.no_eot ? "Yes" : "No");
                    ImGui::BulletText("Parity Errors");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.parity_errors ? "Yes" : "No");
                    ImGui::BulletText("PDT Incomplete");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.pdt_incomplete ? "Yes" : "No");
                    ImGui::BulletText("Timing Error");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.timing_error ? "Yes" : "No");
                    ImGui::BulletText("Unexpected Message");
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", focused_dcs_message->header.unexpected_message ? "Yes" : "No");

                    if (focused_dcs_message->dcp != nullptr)
                    {
                        ImGui::SeparatorText("DCP Info");
                        ImGui::BulletText("Agency");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", focused_dcs_message->dcp->agency.c_str());
                        ImGui::BulletText("Data Format");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%hhu", (uint8_t)focused_dcs_message->dcp->data_format);
                        ImGui::BulletText("Description");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", focused_dcs_message->dcp->description.c_str());
                        ImGui::BulletText("Latitude");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%.2f", focused_dcs_message->dcp->lat);
                        ImGui::BulletText("Longitude");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%.2f", focused_dcs_message->dcp->lon);
                        ImGui::BulletText("Manufacturer");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", focused_dcs_message->dcp->manufacturer.c_str());
                        ImGui::BulletText("Model");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", focused_dcs_message->dcp->model.c_str());
                        ImGui::BulletText("NMC Descriptor");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", focused_dcs_message->dcp->nmc_descriptor.c_str());
                        ImGui::BulletText("State");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%s", focused_dcs_message->dcp->state.c_str());
                        ImGui::BulletText("Transmit Interval (Seconds)");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%d", focused_dcs_message->dcp->transmit_interval);
                        ImGui::BulletText("Transmit Window Size (seconds)");
                        ImGui::SameLine();
                        ImGui::TextDisabled("%d", focused_dcs_message->dcp->transmit_window);

                        if (focused_dcs_message->dcp->pe_info.size() > 0)
                        {
                            ImGui::SeparatorText("Physical Elements");
                            for (PEInfo &this_pe : focused_dcs_message->dcp->pe_info)
                            {
                                ImGui::Spacing();
                                ImGui::TextUnformatted(this_pe.name.c_str());
                                ImGui::BulletText("Base Elevation");
                                ImGui::SameLine();
                                ImGui::TextDisabled("%.2f", this_pe.base_elevation);
                                ImGui::BulletText("Correction");
                                ImGui::SameLine();
                                ImGui::TextDisabled("%.2f", this_pe.correction);
                                ImGui::BulletText("Read to transmit offset (minutes)");
                                ImGui::SameLine();
                                ImGui::TextDisabled("%d", this_pe.read_to_transmit_offset);
                                ImGui::BulletText("Record Interval (minutes)");
                                ImGui::SameLine();
                                ImGui::TextDisabled("%d", this_pe.record_interval);
                            }
                        }
                    }

                    ImGui::PushTextWrapPos(wrap_pos);
                    ImGui::SeparatorText("Data (Hex)");
                    ImGui::TextUnformatted(focused_dcs_message->data_raw.c_str());
                    ImGui::SeparatorText("Data (Ascii)");
                    ImGui::TextUnformatted(focused_dcs_message->data_ascii.c_str());
                    ImGui::SeparatorText("Data Type");
                    ImGui::TextUnformatted(focused_dcs_message->data_type.c_str());
                    ImGui::PopTextWrapPos();

                    if (focused_dcs_message->data_values.size() > 0)
                    {
                        ImGui::SeparatorText("Parsed Data Values");
                        for (DCSValue &this_value : focused_dcs_message->data_values)
                        {
                            ImGui::Spacing();
                            ImGui::TextUnformatted(this_value.name.c_str());
                            ImGui::BulletText("Value");
                            for (std::string &this_reading : this_value.values)
                            {
                                ImGui::SameLine();
                                ImGui::TextDisabled("%s", this_reading.c_str());
                            }

                            ImGui::BulletText("Newest Reading Age (Minutes)");
                            ImGui::SameLine();
                            ImGui::TextDisabled("%d", this_value.reading_age);
                            ImGui::BulletText("Reading Interval (Minutes)");
                            ImGui::SameLine();
                            ImGui::TextDisabled("%d", this_value.interval);
                        }
                    }
                }
                ImGui::End();

                if (!keep_open)
                    focused_dcs_message = nullptr;
            }
        }
    }
}