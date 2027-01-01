/*
    Host test for the TXT items of a service and of a known answer, run like KnownAnswers:

        cd tests/host && make FORCE32=1 mdns/ServiceTxt/ServiceTxt
        bin32/ServiceTxt/ServiceTxt

    Borrowed keys and values must not be copied or freed, must mix with copied ones on update
    and removal, must be sent in replies, and must suppress a reply when a query already knows them.
    Items without '=', without a key or with a wrong length must not make the parser drop a valid
    query or read past the item. Without memory a query is dropped, and the next one is answered.
    A service without items must send one zero byte as its TXT data, and know that record as its own.
    Exits 0 when every case passes.
*/

#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <WiFiUdp.h>

#include <cstdlib>
#include <cstring>
#include <new>

static constexpr char INSTANCE[] = "txtest";
static constexpr uint16_t MDNS_PORT = 5353;
static constexpr uint16_t CLIENT_PORT = 5354;
static constexpr uint16_t TYPE_HINFO = 13;  // not ours, so never answered
static constexpr uint16_t TYPE_TXT = 16;
static constexpr uint32_t SETTLE_MS = 6000;  // probing and announcing done
static constexpr uint32_t REPLY_WAIT_MS = 500;

// Not heap: freeing any of them aborts the test
static const char KEY_A[] PROGMEM = "a";
static const char KEY_B[] PROGMEM = "bb";
static const char KEY_C[] PROGMEM = "c";
static const char VALUE_1[] PROGMEM = "1";
static const char VALUE_2[] PROGMEM = "two";
static const char VALUE_3[] PROGMEM = "three";

static size_t arrayAllocations = 0;  // new[] is what copies a key or value
// Larger than any short item and its record, so only a value length that wrapped gets here
static size_t wrappedAllocations = 0;

void* operator new(size_t size) {
  void* p = malloc(size ? size : 1);
  if (!p) {
    abort();
  }
  return p;
}
void* operator new[](size_t size) {
  ++arrayAllocations;
  if ((200 <= size) && (255 >= size)) {
    ++wrappedAllocations;
  }
  return operator new(size);
}

// Allocations that may fail: from this one on they do, 0 for never
static size_t failFrom = 0;
static size_t nothrowAllocations = 0;

static bool outOfMemory() {
  ++nothrowAllocations;
  return failFrom && (failFrom <= nothrowAllocations);
}

void* operator new(size_t size, const std::nothrow_t&) noexcept {
  return outOfMemory() ? nullptr : operator new(size);
}
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  return outOfMemory() ? nullptr : operator new[](size);
}
void operator delete(void* p) noexcept {
  free(p);
}
void operator delete[](void* p) noexcept {
  free(p);
}
void operator delete(void* p, size_t) noexcept {
  free(p);
}
void operator delete[](void* p, size_t) noexcept {
  free(p);
}

static int failures = 0;

static void check(bool ok, const char* what) {
  Serial.printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
  failures += ok ? 0 : 1;
}

struct Packet {
  uint8_t data[512];
  size_t len = 0;

  void u8(uint8_t v) {
    data[len++] = v;
  }
  void u16(uint16_t v) {
    u8(v >> 8);
    u8(v & 0xff);
  }
  void u32(uint32_t v) {
    u16(v >> 16);
    u16(v & 0xffff);
  }
  void label(const char* s) {
    u8(strlen(s));
    raw(s, strlen(s));
  }
  void raw(const char* s, size_t length) {
    memcpy(&data[len], s, length);
    len += length;
  }
};

// What the service advertises once setup() is done
static const char* const EXPECTED[] = { "a=x", "c=three", "e=" };
#define OURS "\3a=x\7c=three\2e="

// A query of the given type for our instance of the service, plus a second question so it is not a
// legacy query, maybe with a known TXT answer with the given data: each item with its length byte in front
static void buildQuery(Packet& p, const char* service, const char* known, size_t length, uint16_t type) {
  p.len = 0;
  p.u16(0);
  p.u16(0);
  p.u16(2);
  p.u16(known ? 1 : 0);
  p.u16(0);
  p.u16(0);
  const uint16_t instanceOffset = p.len;
  p.label(INSTANCE);
  const uint16_t serviceOffset = p.len;
  p.label(service);
  p.label("_tcp");
  p.label("local");
  p.u8(0);
  p.u16(type);
  p.u16(0x8001);  // IN, unicast reply wanted

  p.label("_other");
  p.u16(0xc000 | (serviceOffset + 1 + strlen(service)));  // _tcp.local
  p.u16(12);
  p.u16(1);

  if (known) {
    p.u16(0xc000 | instanceOffset);
    p.u16(16);
    p.u16(1);
    p.u32(4500);
    p.u16(length);
    memcpy(&p.data[p.len], known, length);
    p.len += length;
  }
}

static bool holds(const uint8_t* reply, int size, const char* s) {
  const size_t n = strlen(s);
  for (int i = 0; i + 1 + (int)n <= size; ++i) {
    if ((n == reply[i]) && (0 == memcmp(&reply[i + 1], s, n))) {
      return true;
    }
  }
  return false;
}

// A TXT record whose data is a single zero byte
static bool holdsEmptyTxt(const uint8_t* reply, int size) {
  for (int i = 0; i + 11 <= size; ++i) {
    // Type, then the class with or without the cache flush bit, TTL, length and data
    if ((0 == memcmp(&reply[i], "\0\x10", 2)) && (0 == (reply[i + 2] & 0x7f)) && (1 == reply[i + 3])
        && (0 == memcmp(&reply[i + 8], "\0\1\0", 3))) {
      return true;
    }
  }
  return false;
}

struct Case {
  const char* name;
  const char* known;
  size_t knownLength;
  bool expectReply;
  uint16_t type = TYPE_TXT;
  size_t failFrom = 0;               // the first allocation without memory
  const char* dynamicKey = nullptr;  // the sketch adds or updates this item for this reply
  bool withoutItems = false;         // ask for the service without items
};

#define ITEMS(s) s, sizeof(s) - 1
static char longItem[256];  // a length byte and 255 characters without '='

static const Case CASES[] = {
  { "reply holds borrowed and copied items", nullptr, 0, true },
  { "known TXT answer suppresses the reply", ITEMS(OURS), false },
  { "a different known value does not", ITEMS("\3a=x\3c=3\2e="), true },
  { "no value is not our empty value", ITEMS("\3a=x\7c=three\1e"), true },
  { "an item without '='", ITEMS("\4flag"), true },
  { "an item without '=' before one with it", ITEMS("\4flag\3x=y"), true },
  { "an item without a key besides ours", ITEMS("\2=b" OURS), true },
  { "an empty item besides ours", ITEMS(OURS "\0"), true },
  { "only an empty item", ITEMS("\0"), true },
  { "255 characters without '='", longItem, sizeof(longItem), true },
  { "no memory for a known answer drops the query", ITEMS(OURS), false, TYPE_TXT, 1 },
  { "no memory for its data", ITEMS(OURS), false, TYPE_TXT, 2 },
  { "no memory for an item", ITEMS(OURS), false, TYPE_TXT, 3 },
  { "no memory for a key", ITEMS(OURS), false, TYPE_TXT, 4 },
  { "no memory for a value", ITEMS(OURS), false, TYPE_TXT, 5 },
  { "no memory to remember a name still sends the reply", nullptr, 0, true, TYPE_TXT, 1 },
  { "the next query with memory is answered", nullptr, 0, true },
  { "an item added for one reply", nullptr, 0, true, TYPE_TXT, 0, "d" },
  { "no memory for it: the reply goes without", nullptr, 0, true, TYPE_TXT, 1, "d" },
  { "no memory for its key", nullptr, 0, true, TYPE_TXT, 2, "d" },
  { "no memory for its value", nullptr, 0, true, TYPE_TXT, 3, "d" },
  { "no memory for an update keeps the old value", nullptr, 0, true, TYPE_TXT, 1, "c" },
  { "an item whose key starts with a zero byte", ITEMS(OURS "\3\0=x"), true },
  { "an item longer than its record drops the query", ITEMS("\x40x=y"), false },
  { "the dropped query leaves no reply for the next one", nullptr, 0, false, TYPE_HINFO },
  { "a service without items sends one zero byte", nullptr, 0, true, TYPE_TXT, 0, nullptr, true },
  { "that known record suppresses its reply", ITEMS("\0"), false, TYPE_TXT, 0, nullptr, true },
  { "so does one without data", "", 0, false, TYPE_TXT, 0, nullptr, true },
  { "another known record does not", ITEMS("\3a=x"), true, TYPE_TXT, 0, nullptr, true },
};

// A response to the service query of setup(): one instance with the TXT items k=<value>, z=1, a
// repeated key and a value that starts with a zero byte
static void buildResponse(Packet& p, unsigned value) {
  char item[16];
  const int length = snprintf(item, sizeof(item), "k=%u", value);
  p.len = 0;
  p.u16(0);
  p.u16(0x8400);  // authoritative response
  p.u16(0);
  p.u16(2);
  p.u16(0);
  p.u16(0);
  const uint16_t serviceOffset = p.len;
  p.label("_find");
  p.label("_tcp");
  p.label("local");
  p.u8(0);
  p.u16(12);
  p.u16(1);
  p.u32(4500);
  p.u16(6);
  const uint16_t instanceOffset = p.len;
  p.label("dev");
  p.u16(0xc000 | serviceOffset);

  p.u16(0xc000 | instanceOffset);
  p.u16(TYPE_TXT);
  p.u16(1);
  p.u32(4500);
  static constexpr char OTHERS[] = "\3z=1\3r=1\3r=2\4b=\0\1";
  p.u16(1 + length + sizeof(OTHERS) - 1);
  p.label(item);
  p.raw(OTHERS, sizeof(OTHERS) - 1);
}

static constexpr unsigned RESPONSES = 40;  // more than the allocations for one of them
static constexpr uint32_t RESPONSE_WAIT_MS = 50;
static unsigned responses = 0;
static unsigned incomplete = 0;  // responses that did not get all their memory
static unsigned foundValue = 0;
static bool foundPart = false;
static bool foundTooEarly = false;  // items without a callback for them
static MDNSResponder::hMDNSServiceQuery query = nullptr;

static void onFound(const MDNSResponder::MDNSServiceInfo& info, MDNSResponder::AnswerType type, bool) {
  if (MDNSResponder::AnswerType::Txt != type) {
    return;
  }
  MDNSResponder::MDNSServiceInfo service = info;
  const char* k = service.value("k");
  const char* z = service.value("z");
  foundPart |= (!k) || (!z);
  foundValue = k ? atoi(k) : 0;
}

static WiFiUDP client;

static bool send(const Packet& p) {
  return client.beginPacket(WiFi.localIP(), MDNS_PORT) && (client.write(p.data, p.len) == p.len)
         && client.endPacket();
}

// Each response fails one allocation later than the one before, until nothing fails.
// True when all were sent.
static bool sendResponses() {
  static uint32_t sentAt = 0;
  if (responses && (millis() - sentAt < RESPONSE_WAIT_MS)) {
    return false;
  }
  incomplete += failFrom && (failFrom <= nothrowAllocations);
  foundTooEarly |= MDNS.hasAnswerTxts(query, 0) && (0 == foundValue);
  failFrom = 0;
  if (RESPONSES == responses) {
    return true;
  }
  static Packet p;
  buildResponse(p, ++responses);
  nothrowAllocations = 0;
  failFrom = responses;
  check(send(p), "response sent");
  sentAt = millis();
  return false;
}

static size_t caseIndex = 0;
static uint32_t caseStart = 0;
static bool sent = false;
static bool gotReply = false;
static bool replyOk = false;

static void onDynamicTxt(const MDNSResponder::hMDNSService service) {
  if ((caseIndex < (sizeof(CASES) / sizeof(CASES[0]))) && CASES[caseIndex].dynamicKey) {
    MDNS.addDynamicServiceTxt(service, CASES[caseIndex].dynamicKey, "1");
  }
}

void setup() {
  Serial.begin(115200);
  longItem[0] = (char)255;
  memset(&longItem[1], 'k', sizeof(longItem) - 1);
  MDNS.begin(INSTANCE);
  MDNSResponder::hMDNSService service = MDNS.addService(INSTANCE, "http", "tcp", 80);

  arrayAllocations = 0;
  check(MDNS.addStaticServiceTxt(service, KEY_A, VALUE_1) && MDNS.addStaticServiceTxt(service, KEY_B, VALUE_2)
          && (0 == arrayAllocations),
        "addStaticServiceTxt copies nothing");
  check(MDNS.addServiceTxt(service, "c", "3") && (2 == arrayAllocations),
        "addServiceTxt still copies");
  // Copied value over a borrowed key, borrowed value over a copied one
  check(MDNS.addServiceTxt(service, "a", "x") && MDNS.addStaticServiceTxt(service, KEY_C, VALUE_3),
        "updates mix borrowed and copied strings");
  check(MDNS.removeServiceTxt(service, "bb"), "a borrowed item is removed without freeing");
  check(MDNS.addServiceTxt(service, "e", ""), "an empty value is accepted");
  check(nullptr != MDNS.addService(INSTANCE, "empty", "tcp", 81), "a service without items is added");

  check(MDNS.setDynamicServiceTxtCallback(service, onDynamicTxt), "a callback for dynamic items");
  query = MDNS.installServiceQuery("find", "tcp", onFound);
  check(nullptr != query, "a service query");

  client.begin(CLIENT_PORT);
}

void loop() {
  MDNS.update();
  if (millis() < SETTLE_MS) {
    return;
  }
  if (caseIndex >= (sizeof(CASES) / sizeof(CASES[0]))) {
    if (!sendResponses()) {
      return;
    }
    check((0 < incomplete) && (RESPONSES > incomplete), "responses without memory at every step");
    check(!foundPart, "the sketch never sees a part of the items");
    check(!foundTooEarly, "items are only available once the sketch was told");
    check(RESPONSES == foundValue, "the last response with memory is found");
    Serial.printf("%s\n", failures ? "FAILED" : "PASSED");
    exit(failures ? 1 : 0);
  }

  const Case& c = CASES[caseIndex];
  if (!sent) {
    static Packet p;
    buildQuery(p, c.withoutItems ? "_empty" : "_http", c.known, c.knownLength, c.type);
    wrappedAllocations = nothrowAllocations = 0;
    failFrom = c.failFrom;
    gotReply = replyOk = false;
    if (!send(p)) {
      Serial.printf("FAIL: %s: query not sent\n", c.name);
      ++failures;
    }
    caseStart = millis();
    sent = true;
    return;
  }

  if (int size = client.parsePacket()) {
    uint8_t reply[1400];
    size = client.read(reply, sizeof(reply));
    gotReply = true;
    replyOk = c.withoutItems ? holdsEmptyTxt(reply, size)
                             : (holds(reply, size, EXPECTED[0]) && holds(reply, size, EXPECTED[1])
                                && holds(reply, size, EXPECTED[2]) && !holds(reply, size, "bb=two")
                                && (holds(reply, size, "d=1") == (c.dynamicKey && !c.failFrom)));
  }
  if (millis() - caseStart < REPLY_WAIT_MS) {
    return;
  }

  const bool reachedFailure = failFrom <= nothrowAllocations;  // always with 0
  failFrom = 0;
  check((c.expectReply ? (gotReply && replyOk) : !gotReply) && (0 == wrappedAllocations) && reachedFailure,
        c.name);
  ++caseIndex;
  sent = false;
}
