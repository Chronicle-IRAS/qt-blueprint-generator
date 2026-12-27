#pragma once

#include "ai/ai_credential_store.h"

// No operating-system reads or writes in settings and network tests.
class MemoryCredentialStore final : public AiCredentialStore
{
public:
    MemoryCredentialStore()
        : AiCredentialStore(QStringLiteral("test-only"))
    {
    }

    unsigned long readError = 0;
    unsigned long writeError = 0;
    int writes = 0;

protected:
    unsigned long readWindows(std::optional<Entry> &out) const override
    {
        if (!readError) out = m_saved;
        return readError;
    }
    unsigned long writeWindows(const std::optional<Entry> &entry) override
    {
        ++writes;
        if (!writeError) m_saved = entry;
        return writeError;
    }

private:
    std::optional<Entry> m_saved;
};
