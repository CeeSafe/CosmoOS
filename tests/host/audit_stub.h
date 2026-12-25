/* audit_stub.h - audit.cee's calls for a host test that is not about the
 * records: the same answers, nothing kept. The test has a cred_current. */
#ifndef HOST_AUDIT_STUB_H
#define HOST_AUDIT_STUB_H

#include <kernel/cred.h>

/* As audit_types.h has them, which would bring in more of the kernel than a test can hold beside the host's headers. */
bool cred_use(uint32_t priv, const char *what, const char *on);
void audit_note(const char *what, const char *on, const char *outcome);

bool cred_use(uint32_t priv, const char *what, const char *on)
{
    (void)what, (void)on;
    return cred_has(cred_current(), priv);
}

void audit_note(const char *what, const char *on, const char *outcome) { (void)what, (void)on, (void)outcome; }

#endif /* HOST_AUDIT_STUB_H */
