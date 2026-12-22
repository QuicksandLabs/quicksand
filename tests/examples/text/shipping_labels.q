// TARGETS: x86-64
// EXPECT: labels: alloc

dataclass Parcel { str to; str city; int grams }

labels(list(Parcel) parcels) {
    for line in (f"{p.to.upper()}, {p.city}" for p in parcels if p.grams <= 2000) {
        print(line)
    }
    for city, weights in ((p.city, [p.grams, floordiv(p.grams, 1000)]) for p in parcels if p.grams > 2000) {
        print("freight", city, weights)
    }
}

parcels = [Parcel("ana", "Hobart", 450), Parcel("ben", "Perth", 3200), Parcel("cy", "Darwin", 1999)]
labels(parcels)
for heavy in (p for p in parcels if p.grams > 1000) {
    print(heavy.to, heavy.grams)
}
