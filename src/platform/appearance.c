#include "appearance.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static int test_override = -1;

void appearance_set_test_override(int light)
{
    test_override = light < 0 ? -1 : (light ? 1 : 0);
}

bool appearance_system_is_light(void)
{
    if (test_override >= 0)
        return test_override == 1;
#ifdef _WIN32
    {
        DWORD value = 0, size = sizeof value;
        if (RegGetValueW(HKEY_CURRENT_USER,
                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                         L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &value,
                         &size) == ERROR_SUCCESS)
            return value != 0;
    }
#endif
    return false;
}
