// TARGETS: x86-64
// EXPECT: capacity: no alloc
generic N
describe(str[N] text) { return N,text.len(),sizeof text }
generic N
wide(utf16[N] text) { return N,text.len() }
generic N
struct Label { str[N] text }
generic N
capacity(Label(N) item) { return N }
str[16] buffer = "hi"
print(describe(buffer),describe("hé"),wide("A𐐨"),capacity(Label("hé")))
