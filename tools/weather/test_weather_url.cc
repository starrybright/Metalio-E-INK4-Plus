// Host test for the self-hosted weather API URL derivation helpers.
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_weather_url tools/weather/test_weather_url.cc
//   /tmp/test_weather_url
#include <cstdio>
#include <string>
#include "business/weather/weather_url.h"

static int failures = 0;

static void CheckEq(const std::string& got, const std::string& expected, const char* what) {
    if (got != expected) {
        ++failures;
        std::printf("FAIL: %s: got=%s expected=%s\n", what, got.c_str(), expected.c_str());
    }
}

int main() {
    // Origin extraction
    CheckEq(WeatherOriginFromUrl("https://xz.example.com/xiaozhi/ota/"), "https://xz.example.com", "origin https");
    CheckEq(WeatherOriginFromUrl("http://192.168.1.10:8003/xiaozhi/ota/"), "http://192.168.1.10:8003", "origin port");
    CheckEq(WeatherOriginFromUrl("https://xz.example.com"), "https://xz.example.com", "origin no path");
    CheckEq(WeatherOriginFromUrl("xz.example.com/xiaozhi/ota/"), "", "origin no scheme");
    CheckEq(WeatherOriginFromUrl("https:///xiaozhi/ota/"), "", "origin empty host");
    CheckEq(WeatherOriginFromUrl(""), "", "origin empty");

    // Derivation from stored Xiaozhi OTA URL
    CheckEq(WeatherLatestUrlFromXiaozhiOtaUrl("https://xz.example.com/xiaozhi/ota/"),
            "https://xz.example.com/weather/latest", "derive tunnel");
    CheckEq(WeatherLatestUrlFromXiaozhiOtaUrl("  https://xz.example.com/xiaozhi/ota/  "),
            "https://xz.example.com/weather/latest", "derive trimmed");
    CheckEq(WeatherLatestUrlFromXiaozhiOtaUrl("http://192.168.1.10:8003/xiaozhi/ota/"),
            "http://192.168.1.10:8003/weather/latest", "derive lan");
    CheckEq(WeatherLatestUrlFromXiaozhiOtaUrl(""), "", "derive unset");
    CheckEq(WeatherLatestUrlFromXiaozhiOtaUrl("https://api.tenclass.net/xiaozhi/ota/"), "", "derive cloud default");

    if (failures == 0) {
        std::printf("WEATHER_URL_HOST_TEST PASS\n");
        return 0;
    }
    std::printf("WEATHER_URL_HOST_TEST FAIL failures=%d\n", failures);
    return 1;
}
