/*
 * Stands in for Maemo's sscd, which tracks the state of the cellular modem.
 *
 * The emulator has no modem. Nokia's daemon then reports "poweroff", which the
 * user interface takes for a fault. This one says that the modem works but has
 * no SIM card, and also answers for the SIM service, which csd only offers
 * while it can talk to a modem.
 */
#include "libc.h"

/* Part of the PT_INTERP header: this is an executable linked like a library */
static const char interp[] __attribute__((section(".interp"), used)) =
    "/lib/ld-linux.so.3";

/* From libdbus-1 */
enum {
    BUS_SYSTEM = 1,
    TYPE_BOOLEAN = 'b',
    TYPE_INT32 = 'i',
    TYPE_STRING = 's',
    TYPE_UINT32 = 'u',
    NAME_FLAG_DO_NOT_QUEUE = 4,
    NAME_PRIMARY_OWNER = 1,
    MESSAGE_METHOD_CALL = 1,
};

typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;

DBusConnection *dbus_bus_get(int type, void *error);
int dbus_bus_request_name(DBusConnection *bus, const char *name,
                          unsigned int flags, void *error);
unsigned int dbus_connection_read_write(DBusConnection *bus, int timeout_ms);
DBusMessage *dbus_connection_pop_message(DBusConnection *bus);
unsigned int dbus_connection_send(DBusConnection *bus, DBusMessage *m,
                                  uint32_t *serial);
int dbus_message_get_type(DBusMessage *m);
unsigned int dbus_message_get_no_reply(DBusMessage *m);
const char *dbus_message_get_interface(DBusMessage *m);
const char *dbus_message_get_member(DBusMessage *m);
DBusMessage *dbus_message_new_method_return(DBusMessage *call);
DBusMessage *dbus_message_new_error(DBusMessage *call, const char *name,
                                    const char *text);
DBusMessage *dbus_message_new_signal(const char *path, const char *interface,
                                     const char *name);
unsigned int dbus_message_append_args(DBusMessage *m, int type, ...);
void dbus_message_unref(DBusMessage *m);

unsigned int sleep(unsigned int seconds);
void exit(int status) __attribute__((noreturn));

#define SSC         "com.nokia.phone.SSC"
#define SSC_PATH    "/com/nokia/phone/SSC"
#define SIM         "com.nokia.phone.SIM"

#define SIM_STATUS_NO_SIM   5

static const char *const modem_state = "simless";

static void reply(DBusConnection *bus, DBusMessage *call)
{
    const char *interface = dbus_message_get_interface(call);
    const char *member = dbus_message_get_member(call);
    DBusMessage *m = NULL;

    if (!interface) {
        interface = "";
    }
    if (!strcmp(interface, SSC)) {
        if (!strcmp(member, "get_modem_state")) {
            m = dbus_message_new_method_return(call);
            dbus_message_append_args(m, TYPE_STRING, &modem_state, 0);
        } else if (!strcmp(member, "get_pin_query_active")) {
            uint32_t active = 0;

            m = dbus_message_new_method_return(call);
            dbus_message_append_args(m, TYPE_BOOLEAN, &active, 0);
        }
    } else if (!strcmp(interface, "Phone.Sim")) {
        if (!strcmp(member, "get_sim_status")) {
            uint32_t status = SIM_STATUS_NO_SIM;
            int32_t error = 0;

            m = dbus_message_new_method_return(call);
            dbus_message_append_args(m, TYPE_UINT32, &status,
                                     TYPE_INT32, &error, 0);
        }
    }
    if (!m) {
        m = dbus_message_new_error(call, SSC ".Errors.NotReady",
                                   "There is no SIM card");
    }
    if (m) {
        dbus_connection_send(bus, m, NULL);
        dbus_message_unref(m);
    }
}

static void __attribute__((used, noreturn)) run(void)
{
    DBusConnection *bus;
    DBusMessage *m;

    while (!(bus = dbus_bus_get(BUS_SYSTEM, NULL))) {
        sleep(1);
    }
    if (dbus_bus_request_name(bus, SSC, NAME_FLAG_DO_NOT_QUEUE, NULL) !=
        NAME_PRIMARY_OWNER) {
        exit(1);
    }
    dbus_bus_request_name(bus, SIM, NAME_FLAG_DO_NOT_QUEUE, NULL);

    m = dbus_message_new_signal(SSC_PATH, SSC, "modem_state_changed_ind");
    if (m) {
        dbus_message_append_args(m, TYPE_STRING, &modem_state, 0);
        dbus_connection_send(bus, m, NULL);
        dbus_message_unref(m);
    }

    while (dbus_connection_read_write(bus, -1)) {
        while ((m = dbus_connection_pop_message(bus))) {
            if (dbus_message_get_type(m) == MESSAGE_METHOD_CALL &&
                !dbus_message_get_no_reply(m)) {
                reply(bus, m);
            }
            dbus_message_unref(m);
        }
    }
    exit(0);
}

void __attribute__((naked, noreturn)) _start(void)
{
    __asm__("bic sp, sp, #7\n"
            "mov fp, #0\n"
            "bl run\n");
}
