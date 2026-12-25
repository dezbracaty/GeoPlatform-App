#include "Printer/PrinterRegistration.hpp"

namespace GeoPlatform::Printer {

ModuleRegistrationList& moduleRegistrations() {
    static ModuleRegistrationList registrations;
    return registrations;
}

void registerModule() {
    moduleRegistrations().execute();
}

} // namespace GeoPlatform::Printer
