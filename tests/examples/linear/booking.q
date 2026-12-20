// TARGETS: x86-64
// EXPECT: book: effects(io.write), no alloc
// EXPECT: cancel: no alloc
linear(commit, fail=cancel) struct Booking {
    int row
    int seat
}

commit(Booking ticket) {
    row, seat = destruct ticket
    print("booked", row, seat)
}

cancel(Booking ticket) {
    row, seat = destruct ticket
    match print("released", row, seat) { err(_) => {} }
}

book(int row, int seat, bool paid) {
    reservation = Booking(row, seat)
    if !paid { return err("payment failed") }
    commit(reservation)
}

book(2, 9, true)
match book(2, 10, false) { err(message) => print(message) }
