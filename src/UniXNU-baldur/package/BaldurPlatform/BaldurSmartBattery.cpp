// SPDX-License-Identifier: BSD-2-Clause-Patent
// AppleSmartBattery for powerd and the menu bar: the readings of BaldurBattery.cpp as an IOPMPowerSource with one pack and one bank
// below it, as macOS 27 looks for them. From iceland's package/power/IcelandBatteryProbe.cpp (applySnapshot, pack, bank); its
// SuperVOOC, OEM and telemetry properties are left out, and nothing here is invented when a reading is missing.
//
// The classes have Apple's names, so this file's constructors run late (scripts/build-baldur-platform.py defers them) and only when no
// class of these names exists.
#include "BaldurPlatform.h"
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

extern "C" void baldur_platform_battery_classes(void) __asm__("__GLOBAL__sub_I_BaldurSmartBattery.cpp");

namespace {

const char kSerial[] = "TB323FU-BATTERY", kName[] = "TB323FU 9000 mAh";   // no serial number of the real pack

void put(OSDictionary *d, const char *key, uint64_t value)
{
    OSNumber *n = OSNumber::withNumber(value, 32);
    if (n) (void)d->setObject(key, n);
    OSSafeReleaseNULL(n);
}

void putLong(OSDictionary *d, const char *key, int64_t value)
{
    OSNumber *n = OSNumber::withNumber((unsigned long long)value, 64);
    if (n) (void)d->setObject(key, n);
    OSSafeReleaseNULL(n);
}

void putText(OSDictionary *d, const char *key, const char *value)
{
    OSString *s = OSString::withCString(value);
    if (s) (void)d->setObject(key, s);
    OSSafeReleaseNULL(s);
}

void putList(OSDictionary *d, const char *key, uint64_t only)
{
    OSArray *list = OSArray::withCapacity(1);
    OSNumber *n = OSNumber::withNumber(only, 32);
    if (list && n && list->setObject(n)) (void)d->setObject(key, list);
    OSSafeReleaseNULL(n);
    OSSafeReleaseNULL(list);
}

}  // namespace

class AppleSmartBatteryBank : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryBank)
};
OSDefineMetaClassAndStructors(AppleSmartBatteryBank, IOService)

class AppleSmartBatteryPack : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryPack)
};
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService)

class AppleSmartBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(AppleSmartBattery)

    IOService *pack = nullptr, *bank = nullptr;
    bool published = false;

    void number(const char *key, int64_t value)
    {
        const OSSymbol *name = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber((unsigned long long)value, 32);
        if (name && n) setPSProperty(name, n);
        OSSafeReleaseNULL(n);
        OSSafeReleaseNULL(name);
    }
    void object(const char *key, OSObject *value)
    {
        const OSSymbol *name = OSSymbol::withCString(key);
        if (name && value) setPSProperty(name, value);
        OSSafeReleaseNULL(name);
    }
    void text(const char *key, const char *value)
    {
        OSString *s = OSString::withCString(value);
        object(key, s);
        OSSafeReleaseNULL(s);
    }

    static IOService *below(IOService *service, IOService *parent)
    {
        if (service && service->init() && service->attach(parent)) return service;
        OSSafeReleaseNULL(service);
        return nullptr;
    }
    static void describe(IOService *service, OSDictionary *data)
    {
        service->setProperty("ID", 0ull, 32);
        service->setProperty("Serial", kSerial);
        service->setProperty("Battery Serial", kSerial);
        service->setProperty("BatteryData", data);
    }

public:
    // From Y700.app: rest at the present charge (BaldurHoldCharge), and for tests a limit (BaldurChargeLimit). Root or the user at the screen.
    IOReturn setProperties(OSObject *properties) override
    {
        OSDictionary *d = OSDynamicCast(OSDictionary, properties);
        OSBoolean *hold = d ? OSDynamicCast(OSBoolean, d->getObject("BaldurHoldCharge")) : nullptr;
        OSNumber *limit = d ? OSDynamicCast(OSNumber, d->getObject("BaldurChargeLimit")) : nullptr;
        if (!hold && !limit) return IOPMPowerSource::setProperties(properties);
        if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess &&
            IOUserClient::clientHasPrivilege(current_task(), "console") != kIOReturnSuccess)
            return kIOReturnNotPrivileged;
        if (limit && !baldur_charge_ask(limit->unsigned32BitValue(), 0, "a test")) return kIOReturnUnsupported;
        return !hold || baldur_charge_hold(hold->isTrue()) ? kIOReturnSuccess : kIOReturnUnsupported;
    }

    void apply(const BaldurBatterySnapshot &s)
    {
        setBatteryInstalled(s.present);
        if (s.externalKnown) {
            setExternalConnected(s.external);
            setExternalChargeCapable(s.external);
            object("AppleRawExternalConnected", s.external ? kOSBooleanTrue : kOSBooleanFalse);
        }
        if (s.externalKnown && s.statusKnown) {
            setIsCharging(s.charging);
            object("FullyCharged", s.full ? kOSBooleanTrue : kOSBooleanFalse);
        }
        setAtCriticalLevel(s.critical);
        // As on Apple Silicon: CurrentCapacity and MaxCapacity in percent, the "Raw" ones and the design in mAh.
        setCurrentCapacity(unsigned(s.percent));
        setMaxCapacity(100);
        setVoltage(s.voltageMv > 0 ? unsigned(s.voltageMv) : 0);
        setAmperage(s.currentMa);
        number("InstantAmperage", s.currentMa);
        setCycleCount(unsigned(s.cycles));
        number("DesignCycleCount9C", 1000);
        const int minutes = s.charging ? s.toFullMin : s.external ? -1 : s.toEmptyMin;
        setTimeRemaining(minutes >= 0 ? minutes : 0xffff);
        number("AvgTimeToEmpty", !s.external && s.toEmptyMin >= 0 ? s.toEmptyMin : 0xffff);
        number("AvgTimeToFull", s.charging && s.toFullMin >= 0 ? s.toFullMin : 0xffff);
        if (s.temperatureKnown) number("Temperature", s.temperatureCenti);
        number("AppleRawCurrentCapacity", s.remainingMah);
        number("AppleRawMaxCapacity", s.fullMah);
        number("NominalChargeCapacity", s.fullMah);
        number("DesignCapacity", s.designMah);
        number("MaximumCapacityPercent", s.healthPercent);
        number("PermanentFailureStatus", 0);
        text("BatteryHealth", "Good");
        text("Serial", kSerial);
        text("Battery Serial", kSerial);
        text("DeviceName", kName);

        if (OSDictionary *data = OSDictionary::withCapacity(12)) {
            putText(data, "Serial", kSerial);
            putText(data, "Battery Serial", kSerial);
            put(data, "DesignCapacity", uint64_t(s.designMah));
            put(data, "AppleRawMaxCapacity", uint64_t(s.fullMah));
            put(data, "NominalChargeCapacity", uint64_t(s.fullMah));
            put(data, "CycleCount", uint64_t(s.cycles));
            put(data, "StateOfCharge", uint64_t(s.percent));
            put(data, "Voltage", uint64_t(s.voltageMv > 0 ? s.voltageMv : 0));
            put(data, "ManufactureDate", 0x5b61u);   // upstream's value: a date powerd accepts, not this pack's
            put(data, "Flags", 0);
            putList(data, "Qmax", uint64_t(s.designMah));
            putList(data, "CellVoltage", uint64_t(s.voltageMv > 0 ? s.voltageMv : 0));
            object("BatteryData", data);
            // The bank is there and filled in before the pack appears, and the pack before the battery: powerd reads them at once.
            const bool fresh = !pack;
            if (!pack) pack = below(OSTypeAlloc(AppleSmartBatteryPack), this);
            if (pack && !bank) bank = below(OSTypeAlloc(AppleSmartBatteryBank), pack);
            if (bank) {
                describe(bank, data);
                bank->setProperty("Index", 0ull, 32);
            }
            if (pack) describe(pack, data);
            if (fresh && bank) bank->registerService();
            if (fresh && pack) pack->registerService();
            data->release();
        }

        if (OSDictionary *adapter = OSDictionary::withCapacity(4)) {
            put(adapter, kIOPMPSAdapterDetailsFamilyKey, s.external ? s.adapterFamily : 0u);
            if (s.external) {
                put(adapter, kIOPMPSAdapterDetailsWattsKey, uint64_t(s.adapterWatts));
                put(adapter, kIOPMPSAdapterDetailsVoltage, uint64_t(s.adapterMv));
                put(adapter, kIOPMPSAdapterDetailsAmperageKey, uint64_t(s.adapterMa));
            }
            object(kIOPMPSAdapterDetailsKey, adapter);
            adapter->release();
        }

        // What a Mac's battery menu and the usual monitors read: why it does not charge (bit 24: held at the charge limit, seen by others on a
        // MacBook at 80 %), and the powers of this moment in mV, mA and mW.
        if (OSDictionary *charger = OSDictionary::withCapacity(2)) {
            putLong(charger, "NotChargingReason", s.held ? 1 << 24 : 0);
            put(charger, "IsCharging", s.charging);
            object("ChargerData", charger);
            charger->release();
        }
        if (OSDictionary *power = OSDictionary::withCapacity(5)) {
            const int64_t in = int64_t(s.inputMv) * s.inputMa / 1000, battery = int64_t(s.voltageMv) * s.currentMa / 1000;
            if (!s.external || in) {                    // without a reading of the input there is no load either
                putLong(power, "SystemVoltageIn", s.inputMv);
                putLong(power, "SystemCurrentIn", s.inputMa);
                putLong(power, "SystemPowerIn", in);
                putLong(power, "SystemLoad", in > battery ? in - battery : 0);
            }
            putLong(power, "BatteryPower", battery);
            object("PowerTelemetryData", power);
            power->release();
        }
        if (s.limitKnown) {
            number("BaldurChargeLimit", s.limit);
            object("BaldurHoldCharge", s.holdWanted ? kOSBooleanTrue : kOSBooleanFalse);
            text("BaldurChargeState", s.limitState);
        }

        updateStatus();   // into the registry, and a message to who listens
        if (!published) {
            published = true;
            registerService();
        }
    }
};
OSDefineMetaClassAndStructors(AppleSmartBattery, IOPMPowerSource)

bool baldur_platform_smart_battery_publish(const BaldurBatterySnapshot &snapshot)
{
    static AppleSmartBattery *battery;
    static bool refused;
    if (!battery && !refused) {
        const char *const names[] = {"AppleSmartBattery", "AppleSmartBatteryPack", "AppleSmartBatteryBank"};
        IOService *platform = IOService::getPlatform();
        AppleSmartBattery *fresh =
            platform && baldur_platform_late_classes(names, 3, baldur_platform_battery_classes) ? OSTypeAlloc(AppleSmartBattery) : nullptr;
        if (fresh && fresh->init() && fresh->attach(platform)) {
            battery = fresh;
            BP_LOG("battery: AppleSmartBattery created");
        } else {
            OSSafeReleaseNULL(fresh);
            refused = true;
            BP_LOG("battery: AppleSmartBattery not created");
        }
    }
    if (!battery) return false;
    battery->apply(snapshot);
    return true;
}
