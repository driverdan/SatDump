#pragma once

#include "common/tracking/tle.h"
#include "core/exception.h"
#include "db/db_handler.h"

namespace satdump
{
    struct IERSInfo
    {
        time_t time = 0;
        double polar_dx = 0;
        double polar_dy = 0;
        double ut1_utc = 0;
        int leap_seconds = 0;
    };

    class IersDBHandler : public DBHandlerBase
    {
    private:
        struct AutoUpdateIersEvent
        {
        };

    public:
        IersDBHandler(std::shared_ptr<DBHandler> h);

        void init();
        void updateIERS();

        IERSInfo getBestIERSInfo(double time);
    };
} // namespace satdump