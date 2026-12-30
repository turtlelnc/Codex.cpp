// Session locks use the portable Lease implementation, so they are defined here.
void Session::release_lock() { lease.reset(); }
bool SessionLockHandoff::acquire(Session *source, std::string &err) {
  try {
    std::error_code ec;
    if (source && source->lease && source->id == session.id &&
        fs::equivalent(source->dir, session.dir, ec)) {
      previous = source;
      session.lease = std::move(previous->lease);
    } else {
      session.lease = std::make_unique<portable::Lease>(
          session.dir, true, (session.id + ".lock").c_str(),
          "Session is in use by another process; stop it before resuming");
    }
    acquired = true;
    return true;
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
}
SessionLockHandoff::~SessionLockHandoff() {
  if (!acquired || committed)
    return;
  if (previous)
    previous->lease = std::move(session.lease);
  else
    session.release_lock();
}
