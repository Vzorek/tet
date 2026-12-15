#include "probe.hpp"
#include "bricks/disnet/esp_now.hpp"
#include "bricks/tet/radio/filtered_radio.hpp"
#include "bricks/tet/radio/firmware_mesh.hpp"
#include "radio_power.hpp"
#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include <atomic>
#include <mutex>
#include <cstring>
#include <cstdio>
#include <string>

using namespace benchprobe;
using namespace bricks;
namespace {
Trial trial;
std::mutex filter_mutex;
Station allowed1{}, allowed2{};
Station address(uint64_t n) {
    Station id{};
    for(int i=5;i>=0;--i) { id.data()[i]=uint8_t(n); n >>= 8; }
    return id;
}
uint64_t clock_ms() {return esp_timer_get_time()/1000;}
void init() {
    // Compares at semaphore bench power without altering persisted game or NVS data.
    ESP_ERROR_CHECK(nvs_flash_init());
    usb_serial_jtag_driver_config_t usb = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t usb_status = usb_serial_jtag_driver_install(&usb);
    if(usb_status != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(usb_status);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t wifi=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(6,WIFI_SECOND_CHAN_NONE));
    static_assert(tet::radio_power == 8);
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(tet::radio_power));
    ESP_ERROR_CHECK(esp_now_init());
    esp_now_peer_info_t peer{};
    memset(peer.peer_addr,0xff,6); peer.channel=6; peer.ifidx=WIFI_IF_STA;
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));
}
}
extern "C" void app_main() {
    init();
    auto& transport = disnet::esp_now::EspNow::singleton();
    tet::FilteredRadio radio(transport, [](const Station& source) {
        std::lock_guard lock(filter_mutex); return source == allowed1 || source == allowed2;
    });
    mesh::RadioLink link(radio, clock_ms, {.queue=tet::firmware_radio_queue});
    std::array<mesh::Link*,1> links{&link};
    mesh::Mesh network(tet::firmware_mesh(transport.my_address(),esp_random()),links);
    std::string line;
    const auto send = [&](auto options, auto bytes) {return network.send(options,bytes);};
    for (;;) {
        network.poll(clock_ms(), [&](const mesh::Received& m){trial.receive(m,clock_ms(),send);});
        char data[160]; int n;
        while ((n=usb_serial_jtag_read_bytes(data,sizeof(data),0))>0) {
            for(int i=0;i<n;++i) {
                if(data[i]!='\n') {if(line.size()<120) line+=data[i]; continue;}
                unsigned token, step; int role; unsigned long long target, a, b;
                if(line=="info") {
                    auto mac=transport.my_address(); printf("PROBE INFO ");
                    for (int j=0;j<6;++j) printf("%02x",mac.data()[j]);
                    int8_t power=0; ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&power));
                    printf(" %d\n",power);
                } else if(sscanf(line.c_str(),"cfg %u %d %u %llx %llx %llx",&token,&role,&step,&target,&a,&b)==6 &&
                          (step == 40 || step == 500) && role>=0 && role<=2) {
                    trial.reset(token,role,step,address(target));
                    { std::lock_guard lock(filter_mutex); allowed1=address(a); allowed2=address(b); }
                    printf("PROBE CFG %u\n",token);
                } else if(line=="start" && trial.interval && trial.role==0) {
                    trial.start(clock_ms()); printf("PROBE START %u\n",unsigned(trial.token));
                } else if(line=="dump" && trial.interval) {
                    for(size_t j=0;j<trial.count();++j) {
                        auto& r=trial.samples[j];
                        printf("ROW %u %u %d %u %d %u %d %d %u %d\n",unsigned(trial.token),unsigned(j),trial.role,
                               unsigned(r.offer_ms),r.admission,unsigned(r.request_ms),r.ack_admission,r.request_hops,
                               unsigned(r.ack_ms),r.ack_hops);
                    }
                    printf("PROBE END %u\n",unsigned(trial.token));
                }
                line.clear(); fflush(stdout);
            }
        }
        trial.issue(clock_ms(),send);
        vTaskDelay(pdMS_TO_TICKS(tet::firmware_loop_ms));
    }
}
