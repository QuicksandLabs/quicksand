// TARGETS: x86-64
// EXPECT: fire: no alloc
// EXPECT: watch: no alloc
// EXPECT: main: alloc
interface Sensor { int read() }

class Gauge {
    int level
    read() { return this.level }
}

class Fixed {
    read() { return 7 }
}

fire(list(fn(int) -> int panic) handlers, int event) {
    total = 0
    for handler in handlers {
        total += handler(event)
    }
    return total
}

watch(dyn Sensor sensor, int limit) {
    above = (int event) { return event + sensor.read() > limit }
    return above(1), above(10)
}

let gauge = Gauge(40)
let fixed = Fixed()
let dyn Sensor main_sensor = gauge
mut list(fn(int) -> int panic) handlers = []
handlers.append((v) { return v + main_sensor.read() })
handlers.append((v) { return v * 2 })
print(fire(handlers, 1))
handlers[1] = (v) { return v - 1 }
print(fire(handlers, 1), handlers.len())
print(watch(gauge, 45), watch(fixed, 10))
