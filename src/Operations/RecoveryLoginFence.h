#ifndef PLAYERBOT_AUTONOMY_RECOVERY_LOGIN_FENCE_H
#define PLAYERBOT_AUTONOMY_RECOVERY_LOGIN_FENCE_H

#include <cstdint>

namespace PlayerbotAutonomy
{
// World-thread only. The existing PlayerbotHolder veto is called at ingress
// and before materialization. Its duplicate-pending guard prevents another
// caller from submitting a second login while our request is pending.
class RecoveryLoginFence
{
public:
    void Begin(std::uint64_t operation, std::uint32_t guid, std::uint64_t expires)
    {
        _operation = operation;
        _guid = guid;
        _expires = expires;
        _issuing = true;
        _ingress = false;
    }
    void FinishIssuance() { _issuing = false; }
    void Clear() { *this = {}; }
    std::uint64_t Operation() const { return _operation; }
    std::uint32_t Guid() const { return _guid; }
    bool Expired(std::uint64_t now) const { return now >= _expires; }

    bool Allow(std::uint32_t guid, std::uint64_t now, bool pending)
    {
        if (!_operation || !guid || guid != _guid || Expired(now))
            return false;
        if (pending)
            return _ingress;  // The single issued request is still in botLoading.
        if (!_issuing || _ingress)
            return false;
        _ingress = true;
        return true;
    }

private:
    std::uint64_t _operation = 0, _expires = 0;
    std::uint32_t _guid = 0;
    bool _issuing = false, _ingress = false;
};
} // namespace PlayerbotAutonomy
#endif
