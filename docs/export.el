;; Batch export org-mode files to RST for Sphinx.
;; Usage (repo root): emacs --batch -l docs/export.el
;; Org under docs/orgmode/ is the source. RST under docs/source/ is generated.
(require 'package)
(add-to-list 'package-archives '("melpa" . "https://melpa.org/packages/") t)
(package-initialize)

(unless (package-installed-p 'ox-rst)
  (package-refresh-contents)
  (package-install 'ox-rst))

(require 'ox-rst)

(defun capnp-janet-manual-link (text backend _info)
  "Keep links between Org chapters on the published HTML pages."
  (if (eq backend 'rst)
      (replace-regexp-in-string
       "<\\([[:alnum:]_./-]+\\)\\.rst\\(#[^>]+\\)?>" "<\\1.html\\2>" text)
    text))

(add-to-list 'org-export-filter-link-functions #'capnp-janet-manual-link)
(require 'ox-publish)

;; ox-rst 2025-04 needs org-element-type-p (Org 9.7+). Ubuntu emacs-nox is 29/9.6.
(require 'org-element)
(unless (fboundp 'org-element-type-p)
  (defun org-element-type-p (node types)
    (memq (org-element-type node)
          (if (listp types) types (list types)))))

(setq org-export-with-section-numbers nil)
(setq org-export-with-toc nil)
(setq org-export-with-author nil)
(setq org-export-with-timestamps nil)
(setq org-rst-headline-underline ?-)

(setq org-publish-project-alist
      '(("capnp-janet-rst"
         :base-directory "./docs/orgmode/"
         :base-extension "org"
         :publishing-directory "./docs/source/"
         :publishing-function org-rst-publish-to-rst
         :recursive t
         :headline-levels 4
         :with-toc nil
         :section-numbers nil
         :with-author nil)))

(org-publish "capnp-janet-rst" t)

;; A standalone error page keeps its links and styles at any request depth.
(require 'ox-html)
(let* ((root (file-name-directory load-file-name))
       (target (expand-file-name "source/404.html" root)))
  (with-current-buffer (find-file-noselect (expand-file-name "404.org" root))
    (org-export-to-file 'html target nil nil nil nil)
    (kill-buffer)))
