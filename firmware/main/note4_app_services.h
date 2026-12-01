#ifndef NOTE4_APP_SERVICES_H_
#define NOTE4_APP_SERVICES_H_

class Note4PluginManager;
class Note4TextStream;

// Shared singleton services exposed for CLI/transport integrations.
Note4TextStream& Note4GetTextStream();
Note4PluginManager& Note4GetPluginManager();

#endif  // NOTE4_APP_SERVICES_H_
