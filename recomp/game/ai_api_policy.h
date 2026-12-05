// The policies behind the AI API (docs/AI_API.md §4).
#pragma once
#include "ai_api.h"

#include <memory>

namespace pes6::aiapi
{
    // The game's own AI. Its decision code (0x96F290 and its call tree) has just run on the real state; the host
    // captured the result and undid every byte it changed. decide() hands the captured Intent back, and the host
    // applies it through the same path as any policy's (applyIntent).
    class ReferencePolicy final : public Policy
    {
    public:
        const char *name() const override { return "reference"; }
        void setCaptured(const Intent &in) { captured_ = in; }
        void decide(const Observation &, int, uint32_t due, Intent out[11]) override
        {
            for (int i = 0; i < 11; ++i)
                if (due & (1u << i))
                    out[i] = captured_;
        }

    private:
        Intent captured_{};
    };

    // an alternative policy by name (ai_api_policy.cpp): "simple"; nullptr if unknown
    std::unique_ptr<Policy> makePolicy(const char *name);
}
