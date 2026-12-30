// Session locks use the portable Lease implementation, so they are defined here.
void Session::release_lock() { lease.reset(); }
static bool lock_session(Session &s, Session *previous, std::string &err) {
  try {
    if (previous && previous->id == s.id && previous->lease)
      s.lease = std::move(previous->lease);
    else
      s.lease =
          std::make_unique<portable::Lease>(s.dir, true, (s.id + ".lock").c_str(),
                                            "Session is in use by another process; stop it before resuming");
    return true;
  } catch (const std::exception &e) {
    err = e.what();
    return false;
  }
}
static void unlock_session(Session &s, Session *previous) {
  if (s.lease && previous && previous->id == s.id)
    previous->lease = std::move(s.lease);
  else
    s.lease.reset();
}
