from pathlib import Path
p=Path('libdesk-ui/src/ui/files/file_browser.cpp')
data=p.read_text()
needle='''        searchHit->setSize((*search)->width(), (*search)->height());
      }
    }

  private:
    void fold'''
repl='''        searchHit->setSize((*search)->width(), (*search)->height());
        if ((*search)->visible() && std::getenv("DESK_FILES_GEOMETRY") != nullptr && !(*search)->children().empty()) {
          float x, y, gx, gy;
          Node::mapToScene(*search, 0.0F, 0.0F, x, y);
          const Node* icon = (*search)->children()[0].get();
          Node::mapToScene(icon, 0.0F, 0.0F, gx, gy);
          kLog.debug("probe-search {} {} {} {} {} {} {} {} {} {}", m_collapsed, x, y, (*search)->width(), (*search)->height(),
                     gx, gy, icon->width(), icon->height(), rect.width);
        }
      }
    }

  private:
    void fold'''
assert data.count(needle)==1
p.write_text(data.replace(needle,repl))
