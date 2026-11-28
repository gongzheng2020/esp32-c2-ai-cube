#![no_std]
#![no_main]

use esp_backtrace as _;
use esp_hal::clock::CpuClock;
use esp_hal::gpio::{AnyPin, DriveMode, Flex, InputConfig, OutputConfig, Pull};
use esp_hal::time::{Duration, Instant};

esp_bootloader_esp_idf::esp_app_desc!();

const SDA: u8 = 18;
const SCL: u8 = 10;

fn pin(pin: u8) -> Flex<'static> {
    let mut f = Flex::new(unsafe { AnyPin::steal(pin) });
    f.apply_input_config(&InputConfig::default().with_pull(Pull::Up));
    f.apply_output_config(&OutputConfig::default().with_drive_mode(DriveMode::OpenDrain).with_pull(Pull::Up));
    f.set_input_enable(true);
    f.set_output_enable(true);
    f.set_high();
    f
}

fn wait_us(us: u64) {
    let t = Instant::now();
    while t.elapsed() < Duration::from_micros(us) {
        core::hint::spin_loop();
    }
}

fn rise_test(name: &str, num: u8) {
    let mut f = pin(num);
    f.set_low();
    wait_us(200);
    let low = f.is_high();
    f.set_high();

    let mut samples = [false; 12];
    for s in samples.iter_mut() {
        wait_us(20);
        *s = f.is_high();
    }
    esp_println::println!("{} low_read={} rise: {:?}", name, low, samples);
}

#[esp_hal::main]
fn main() -> ! {
    let _ = esp_hal::init(esp_hal::Config::default().with_cpu_clock(CpuClock::_120MHz));
    esp_println::println!("rise test");

    rise_test("SCL(GPIO10)", SCL);
    rise_test("SDA(GPIO18)", SDA);

    esp_println::println!("done");
    loop {}
}
