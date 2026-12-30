CliSession::Action CliSession::display_command(const std::string &token, const std::string &args) {
  if (token == "/mouse") {
    if (!tui) {
      say("/mouse needs the TUI.", true);
      return Action::Handled;
    }
    const bool on = args == "on" ? true : args == "off" ? false : !tui->mouse();
    tui->set_mouse(on);
    say(on ? "Mouse capture on: wheel scrolls the transcript. Hold Option (Terminal/iTerm2) or Shift to "
             "select text."
           : "Mouse capture off: select text with the mouse; scroll with ctrl+u / ctrl+d.");
    return Action::Handled;
  }
  if (token == "/copy" && (args == "code" || args.rfind("code ", 0) == 0)) {
    if (conversation.last_assistant.empty()) {
      say("There is no assistant response to copy.", true);
      return Action::Handled;
    }
    const auto blocks = extract_code_blocks(conversation.last_assistant);
    if (blocks.empty()) {
      say("The last response has no code blocks.", true);
      return Action::Handled;
    }
    size_t n = blocks.size();
    const std::string num = trim(args.substr(4));
    if (!num.empty()) {
      try {
        n = std::stoul(num);
      } catch (...) {
        n = 0;
      }
      if (n < 1 || n > blocks.size()) {
        say("Usage: /copy code [1-" + std::to_string(blocks.size()) + "]", true);
        return Action::Handled;
      }
    } else if (blocks.size() > 1 && tui) {
      std::vector<std::string> labels;
      for (size_t i = 0; i < blocks.size(); ++i) {
        std::string first = blocks[i].text.substr(0, blocks[i].text.find('\n'));
        if (first.size() > 40) {
          size_t cut = 40;
          while (cut > 0 && (static_cast<unsigned char>(first[cut]) & 0xC0) == 0x80)
            --cut;
          first = first.substr(0, cut) + "…";
        }
        labels.push_back("#" + std::to_string(i + 1) + (blocks[i].lang.empty() ? "" : " " + blocks[i].lang) +
                         "  " + first);
      }
      const int c = tui->choose("Copy which code block?", labels, blocks.size() - 1);
      if (c < 0)
        return Action::Handled;
      n = static_cast<size_t>(c) + 1;
    }
    const auto &block = blocks[n - 1];
    const std::string e = clipboard_copy(block.text);
    if (!e.empty())
      say(e, true);
    else
      say("Copied code block " + std::to_string(n) + (block.lang.empty() ? "" : " (" + block.lang + ")") +
          ".");
    return Action::Handled;
  }
  if (token == "/copy") {
    if (conversation.last_assistant.empty()) {
      say("There is no assistant response to copy.", true);
      return Action::Handled;
    }
    const std::string e = clipboard_copy(conversation.last_assistant);
    if (!e.empty())
      say(e, true);
    else
      say("Copied last response as markdown.");
    return Action::Handled;
  }
  return Action::Unhandled;
}
