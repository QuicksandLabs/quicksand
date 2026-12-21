// TARGETS: x86-64
// EXPECT: lowest: no alloc

dataclass Particle { float3 pos; float3 vel }

float panic lowest(list(Particle) particles) {
    mut y = particles[0].pos.y
    for p in particles {
        if p.pos.y < y { y = p.pos.y }
    }
    return y
}

mut soa particles = [Particle(float3(0.0, 10.0, 0.0), float3(1.0, (float) i, 0.5)) for i in 0..2]
for frame in 0..3 {
    for p in particles {
        p.vel.y -= (float) (9.75 * 0.25)
        p.pos = p.pos + p.vel * 0.25
    }
}
for p in particles {
    print(p.pos)
}
print(lowest(particles))
